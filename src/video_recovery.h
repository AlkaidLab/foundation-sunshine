/**
 * @file src/video_recovery.h
 * @brief Per-stream video recovery requests and encoder-side accounting.
 */
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <utility>

namespace video {
  enum class idr_source_e { startup, client, display, usb, rebuild, hdr, bitrate, fallback, count };
  enum class rfi_result_e { recovery, unsupported, invalid_range, dpb_limit, driver_error, ltr_disabled, no_anchor, count };

  using recovery_clock = std::chrono::steady_clock;
  using idr_counts_t = std::array<std::uint64_t, static_cast<size_t>(idr_source_e::count)>;

  struct recovery_batch_t {
    recovery_clock::time_point requested;
    idr_counts_t idr {};
    std::uint64_t rfi = 0;
    std::int64_t first = 0, last = 0;
    bool invalid = false;
    recovery_clock::time_point first_rfi {};
  };

  // One producer per control path, one encoder consumer. Coalesce bursts
  // without losing the earliest affected frame or the oldest request time.
  class recovery_requests_t {
  public:
    template <class Frames>
    void
    attach(const std::shared_ptr<Frames> &frames) {
      std::lock_guard lock(mutex);
      wake = [weak = std::weak_ptr(frames)] {
        if (auto frames = weak.lock()) frames->wake();
      };
    }

    void
    request_idr(idr_source_e source) {
      post([&] { ++batch.idr[static_cast<size_t>(source)]; });
    }

    void
    invalidate(std::int64_t first, std::int64_t last) {
      post([&] {
        if (!batch.rfi) batch.first_rfi = recovery_clock::now();
        batch.invalid |= first < 0 || last < first;
        batch.first = batch.rfi ? std::min(batch.first, first) : first;
        batch.last = batch.rfi ? std::max(batch.last, last) : last;
        ++batch.rfi;
      });
    }

    bool
    pending() const {
      return ready.load(std::memory_order_acquire);
    }

    recovery_batch_t
    take() {
      std::lock_guard lock(mutex);
      ready.store(false, std::memory_order_release);
      return std::exchange(batch, {});
    }

  private:
    template <class Update>
    void
    post(Update update) {
      std::lock_guard lock(mutex);
      if (!pending()) batch.requested = recovery_clock::now();
      update();
      // Waiters read only the atomic predicate while holding the frame lock.
      if (!ready.exchange(true, std::memory_order_release) && wake) wake();
    }

    std::mutex mutex;
    std::atomic_bool ready { false };
    std::function<void()> wake;
    recovery_batch_t batch {};
  };

  struct recovery_latency_t {
    std::uint64_t samples = 0;
    std::chrono::microseconds total {}, peak {};

    void
    add(recovery_clock::duration duration) {
      const auto us = std::chrono::duration_cast<std::chrono::microseconds>(duration);
      ++samples;
      total += us;
      peak = std::max(peak, us);
    }
  };

  // Encoder thread only. Track exceptional inputs by PTS, since an AMF
  // submission can return an older packet or no packet at all.
  class recovery_tracker_t {
    struct ticket_t {
      recovery_clock::time_point requested;
      std::optional<idr_source_e> idr;
      std::uint64_t first = 0;
      std::optional<recovery_clock::time_point> first_rfi {};
    };

  public:
    bool
    pending() const {
      return next.has_value();
    }

    bool
    needs_idr() const {
      return next && next->idr;
    }

    void
    request_idr(idr_source_e source, recovery_clock::time_point when) {
      ++requests[static_cast<size_t>(source)];
      if (!next) next = ticket_t { when, source };
      else {
        next->requested = std::min(when, next->requested);
        if (!next->idr) next->idr = source;
      }
    }

    template <class Invalidate>
    bool
    consume(const recovery_batch_t &batch, Invalidate invalidate) {
      bool explicit_idr = false;
      for (size_t i = 0; i < batch.idr.size(); ++i) {
        if (batch.idr[i]) {
          request_idr(static_cast<idr_source_e>(i), batch.requested);
          requests[i] += batch.idr[i] - 1;
          explicit_idr = true;
        }
      }
      rfi_requests += batch.rfi;
      if (!batch.rfi) return explicit_idr;
      const auto rfi_time = batch.first_rfi == recovery_clock::time_point {} ? batch.requested : batch.first_rfi;
      if (needs_idr()) {
        if (!next->first_rfi) next->first_rfi = rfi_time;
        return true;
      }

      const auto first = static_cast<std::uint64_t>(batch.first);
      const auto last = static_cast<std::uint64_t>(batch.last);
      const auto already_pending = std::any_of(in_flight.begin(), in_flight.end(), [&](const auto &entry) {
        return (entry.second.idr || first >= entry.second.first) && last < entry.first;
      });
      if (!batch.invalid && (last < last_idr || (first >= covered_first && last < covered_until) || already_pending)) {
        covered += batch.rfi;
        return false;
      }

      const auto start = next ? std::min(first, next->first) : first;
      const auto result = batch.invalid || first > last_submitted ? rfi_result_e::invalid_range : invalidate(start, last);
      if (result == rfi_result_e::recovery) {
        if (!next) next = ticket_t { batch.requested, std::nullopt, start };
        next->first = start;
      }
      else {
        fallback(result, batch.requested);
      }
      if (!next->first_rfi) next->first_rfi = rfi_time;
      return true;
    }

    void
    fallback(rfi_result_e reason, recovery_clock::time_point when) {
      ++fallbacks[static_cast<size_t>(reason)];
      request_idr(idr_source_e::fallback, when);
    }

    // A driver-side RFI failure discovered during idle output polling also
    // interrupts the wait. Consume this edge once so a held HDR input does
    // not spin while the metadata analyzer is still warming up.
    bool
    retry_due() const {
      return retry;
    }

    void
    attempting() {
      retry = false;
    }

    bool
    awaiting_rfi(std::uint64_t index) const {
      const auto it = in_flight.find(index);
      return it != in_flight.end() && !it->second.idr;
    }

    void
    submitted(std::uint64_t index, recovery_clock::time_point begin) {
      last_submitted = index;
      // Bound missing outputs by input progress even if no new recovery
      // arrives. A dropped input must not suppress a retry indefinitely.
      while (!in_flight.empty() && index >= in_flight.begin()->first + 256) {
        in_flight.erase(in_flight.begin());
        ++missed;
      }
      if (!next) return;
      to_submit.add(begin - next->requested);
      if (next->first_rfi) rfi_to_submit.add(begin - *next->first_rfi);
      in_flight.emplace(index, *next);
      next.reset();
    }

    void
    output(std::uint64_t index, bool idr, bool after_rfi, recovery_clock::time_point ready) {
      if (idr) {
        last_idr = std::max(last_idr, index);
        ++idr_outputs;
      }
      if (after_rfi && !idr) ++rfi_outputs;
      const auto it = in_flight.find(index);
      if (it == in_flight.end()) {
        if (idr) ++unrequested_idr;
        return;
      }
      const auto &ticket = it->second;
      if (idr && !ticket.idr) ++unrequested_idr;
      if (idr || (!ticket.idr && after_rfi)) {
        to_output.add(ready - ticket.requested);
        if (ticket.first_rfi) rfi_to_output.add(ready - *ticket.first_rfi);
        if (!idr && index > covered_until) {
          covered_first = ticket.first;
          covered_until = index;
        }
      }
      else {
        ++missed;
        // A delayed RFI failure may arrive in the call that just accepted
        // a newer IDR. That submission already supersedes this recovery.
        const bool superseded = std::any_of(std::next(it), in_flight.end(), [](const auto &entry) {
          return entry.second.idr.has_value();
        });
        if (!ticket.idr && index > last_idr && !superseded) {
          fallback(rfi_result_e::driver_error, ticket.requested);
          next->first_rfi = ticket.first_rfi;
          retry = true;
        }
      }
      in_flight.erase(it);
    }

    void
    rebuilt() {
      missed += in_flight.size();
      in_flight.clear();
      last_submitted = last_idr = covered_first = covered_until = 0;
      request_idr(idr_source_e::rebuild, recovery_clock::now());
    }

    std::string
    summary() const {
      std::ostringstream out;
      const auto latency = [&](const char *name, const recovery_latency_t &value) {
        if (value.samples) out << " " << name << "_us(n/avg/max)=" << value.samples << "/"
                               << value.total.count() / value.samples << "/" << value.peak.count();
      };
      out << "IDR requests(startup/client/display/usb/rebuild/hdr/bitrate/fallback)=";
      for (size_t i = 0; i < requests.size(); ++i) out << (i ? "/" : "") << requests[i];
      out << " RFI requests=" << rfi_requests << " covered=" << covered
          << " fallback(unsupported/range/dpb/driver/ltr_off/no_anchor)=";
      for (size_t i = 1; i < fallbacks.size(); ++i) out << (i > 1 ? "/" : "") << fallbacks[i];
      out << " output(idr/unrequested_idr/rfi)=" << idr_outputs << "/" << unrequested_idr << "/" << rfi_outputs
          << " unmatched=" << missed << " pending=" << (in_flight.size() + pending());
      latency("request_to_encode_begin", to_submit);
      latency("request_to_packet_ready", to_output);
      latency("rfi_to_encode_begin", rfi_to_submit);
      latency("rfi_to_packet_ready", rfi_to_output);
      return out.str();
    }

    idr_counts_t requests {};
    std::array<std::uint64_t, static_cast<size_t>(rfi_result_e::count)> fallbacks {};
    std::uint64_t rfi_requests = 0, covered = 0, idr_outputs = 0, unrequested_idr = 0, rfi_outputs = 0, missed = 0;
    recovery_latency_t to_submit, to_output, rfi_to_submit, rfi_to_output;

  private:
    bool retry = false;
    std::optional<ticket_t> next;
    std::map<std::uint64_t, ticket_t> in_flight;
    std::uint64_t last_submitted = 0, last_idr = 0;
    std::uint64_t covered_first = 0, covered_until = 0;
  };
}  // namespace video
