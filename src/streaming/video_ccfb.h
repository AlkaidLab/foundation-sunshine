#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string_view>

#include "third-party/moonlight-common-c/src/RtpCcfb.h"

namespace streaming {
  // All state belongs to one negotiated video session. A report can arrive
  // before the socket call returns; retain it, but count only submitted packets.
  class video_ccfb_t {
  public:
    using clock = std::chrono::steady_clock;
    struct span_t {
      std::uint64_t frame;
      double tx_ms, rx_ms;
    };
    struct stats_t {
      std::uint64_t sent {}, covered {}, received {}, ce {}, parity_received {}, all_shards_timed_frames {};
      std::optional<span_t> peak_regular, peak_idr;
    };

    // Two settled 250ms send cohorts, with a 250ms feedback grace period.
    // These are diagnostic samples, not a congestion decision or final loss.
    static constexpr auto observation_interval = std::chrono::milliseconds { 250 };
    struct cohort_t {
      bool retained = false;
      std::uint64_t sent {}, covered {}, received {}, ce {}, timed {};
      std::uint64_t submitted_bytes {}, confirmed_bytes {};
    };
    struct observation_t {
      cohort_t earlier, recent;
      std::optional<double> newest_covered_submit_age_ms, relative_delay_change_ms;
    };

    // Read the existing bounded ledger. Never refresh coverage on a duplicate
    // report or treat a slot overwritten before observation as a zero-loss sample.
    observation_t
    observe(clock::time_point now) const {
      std::lock_guard lock(mutex_);
      observation_t result;
      const auto end = now - observation_interval;
      const auto middle = end - observation_interval;
      const auto begin = middle - observation_interval;
      const auto retained = [&](auto start) {
        return first_submit_ && *first_submit_ <= start &&
               (!last_evicted_submit_ || *last_evicted_submit_ < start);
      };
      result.earlier.retained = retained(begin);
      result.recent.retained = retained(middle);
      std::optional<clock::time_point> newest_covered;
      const packet_t *anchor = nullptr;
      double earlier_sum = 0, recent_sum = 0;
      for (const auto &pkt : packets_) {
        if (!pkt.sent || pkt.submitted_at > now) continue;
        if (pkt.covered && (!newest_covered || pkt.submitted_at > *newest_covered)) newest_covered = pkt.submitted_at;
        if (pkt.submitted_at < begin || pkt.submitted_at >= end) continue;
        const bool recent = pkt.submitted_at >= middle;
        auto &cohort = recent ? result.recent : result.earlier;
        ++cohort.sent;
        cohort.covered += pkt.covered;
        cohort.received += pkt.received;
        cohort.ce += pkt.ce;
        cohort.submitted_bytes += pkt.payload_bytes;
        if (pkt.received) cohort.confirmed_bytes += pkt.payload_bytes;
        if (!pkt.timed) continue;
        ++cohort.timed;
        if (!anchor) anchor = &pkt;
        const double rx_ms = std::int32_t(pkt.arrival - anchor->arrival) * (1000.0 / 65536);
        const double tx_ms = std::chrono::duration<double, std::milli>(pkt.submitted_at - anchor->submitted_at).count();
        (recent ? recent_sum : earlier_sum) += rx_ms - tx_ms;
      }
      if (newest_covered) result.newest_covered_submit_age_ms = std::chrono::duration<double, std::milli>(now - *newest_covered).count();
      if (result.earlier.retained && result.recent.retained && result.earlier.timed && result.recent.timed) {
        result.relative_delay_change_ms = recent_sum / result.recent.timed - earlier_sum / result.earlier.timed;
      }
      return result;
    }

    std::optional<observation_t>
    observe_if_due(clock::time_point now) {
      // Lock-free cadence stamp. The CAS lets only one caller claim a due sample;
      // observe() still locks the ledger that the send thread writes.
      auto due = next_observation_.load(std::memory_order_relaxed);
      const auto next = (now + observation_interval).time_since_epoch().count();
      if (now.time_since_epoch().count() < due ||
          !next_observation_.compare_exchange_strong(due, next, std::memory_order_relaxed)) {
        return {};
      }
      return observe(now);
    }

    void
    prepare(std::uint64_t seq, std::size_t count, std::uint64_t frame, bool idr, std::uint64_t parity_begin) {
      std::lock_guard lock(mutex_);
      auto &f = frames_[frame % frames_.size()];
      if (!f.sent || f.frame != frame) {
        f = {};
        f.frame = frame;
        f.idr = idr;
      }
      for (std::size_t i = 0; i < count; ++i) {
        auto number = seq + i;
        auto &pkt = packets_[number % packets_.size()];
        if (pkt.sent && (!last_evicted_submit_ || pkt.submitted_at > *last_evicted_submit_)) last_evicted_submit_ = pkt.submitted_at;
        pkt = { number + 1, frame, last_rts_, number >= parity_begin };
      }
      newest_ = seq + count - 1;
    }

    void
    submitted(std::uint64_t seq, std::size_t count, clock::time_point now, std::size_t payload_bytes) {
      std::lock_guard lock(mutex_);
      if (count && !first_submit_) first_submit_ = now;
      for (std::size_t i = 0; i < count; ++i) {
        auto &pkt = packets_[(seq + i) % packets_.size()];
        auto &f = frames_[pkt.frame % frames_.size()];
        if (f.sent == 0) f.first_tx = now;
        ++f.sent;
        f.last_tx = now;
        pkt.sent = true;
        pkt.submitted_at = now;
        pkt.payload_bytes = payload_bytes;
        ++stats_.sent;
        stats_.covered += pkt.covered;
        stats_.received += pkt.received;
        stats_.parity_received += pkt.received && pkt.parity;
        stats_.ce += pkt.ce;
        if (pkt.timed) record_time(f, pkt.arrival);
      }
    }

    void
    finish(std::uint64_t frame) {
      std::lock_guard lock(mutex_);
      auto &f = frames_[frame % frames_.size()];
      if (f.frame == frame && f.sent) {
        f.finished = true;
        complete(f);
      }
    }

    std::optional<stats_t>
    feedback(std::string_view payload, clock::time_point now, clock::duration log_interval = std::chrono::seconds(5),
      bool *matched_out = nullptr) {
      // Report a valid ledger match even when aggregate stats are rate-limited.
      if (matched_out) {
        *matched_out = false;
      }
      auto p = reinterpret_cast<const std::uint8_t *>(payload.data());
      if (!ccfbValid(p, payload.size())) return {};
      std::lock_guard lock(mutex_);
      const auto rts = ccfbRead32(p + payload.size() - 4);
      const auto count = ccfbRead16(p + 14);
      const auto wire = ccfbRead16(p + 12);
      // Older (reordered) reports unwrap relative to the last report rather
      // than a sender which could already be in the next sequence epoch.
      const bool older = last_rts_ && std::int32_t(rts - *last_rts_) < 0;
      const auto reference = older ? last_report_seq_ : newest_;
      const auto begin = static_cast<std::int64_t>(reference) + std::int16_t(wire - std::uint16_t(reference));
      if (!count || begin + count <= 0 || begin > static_cast<std::int64_t>(newest_)) return {};
      bool matched = false;
      for (int i = 0; i < count; ++i) {
        const auto seq = begin + i;
        if (seq < 0) continue;
        auto &pkt = packets_[seq % packets_.size()];
        if (pkt.tag != static_cast<std::uint64_t>(seq) + 1) continue;
        // A report already seen before this shard was prepared establishes a
        // lower bound on its feedback timestamp, even after the wire ID repeats.
        if (pkt.earliest_rts && std::int32_t(rts - *pkt.earliest_rts) < 0) continue;
        matched = true;
        if (!pkt.covered && pkt.sent) ++stats_.covered;
        pkt.covered = true;
        const auto word = ccfbRead16(p + 16 + 2 * i);
        if (!(word & 0x8000)) continue;
        if (!pkt.received) {
          stats_.received += pkt.sent;
          stats_.parity_received += pkt.sent && pkt.parity;
          pkt.received = true;
        }
        if (!pkt.ce && (word & 0x6000) == 0x6000) {
          stats_.ce += pkt.sent;
          pkt.ce = true;
        }
        const unsigned ato = word & 0x1fff;
        auto &f = frames_[pkt.frame % frames_.size()];
        if (pkt.timed || ato > 0x1ffd || f.frame != pkt.frame) continue;
        pkt.timed = true;
        pkt.arrival = rts - ato * 64u;
        if (pkt.sent) record_time(f, pkt.arrival);
      }
      if (!matched) return {};
      if (matched_out) {
        *matched_out = true;
      }
      if (!older) {
        last_rts_ = rts;
        last_report_seq_ = std::max(last_report_seq_, std::min<std::uint64_t>(begin + count - 1, newest_));
      }
      if (now < next_log_) return {};
      // Only diagnostic publication is throttled; every valid report above
      // still updates the ledger. This interval is not a control-loop period.
      next_log_ = now + log_interval;
      auto window = stats_;
      stats_.peak_regular.reset();
      stats_.peak_idr.reset();
      return window;
    }

  private:
    struct packet_t {
      std::uint64_t tag, frame;
      std::optional<std::uint32_t> earliest_rts;
      bool parity, covered {}, received {}, ce {}, timed {}, sent {};
      std::uint32_t arrival {};
      clock::time_point submitted_at {};
      std::size_t payload_bytes {};
    };
    struct frame_t {
      std::uint64_t frame {};
      std::size_t sent {}, timed {};
      bool idr {}, finished {}, published {};
      clock::time_point first_tx, last_tx;
      std::uint32_t rx_base {};
      std::int32_t min_rx {}, max_rx {};
    };
    void
    record_time(frame_t &f, std::uint32_t arrival) {
      if (!f.timed) f.rx_base = arrival;
      const auto delta = std::int32_t(arrival - f.rx_base);
      f.min_rx = std::min(delta, f.min_rx);
      f.max_rx = std::max(delta, f.max_rx);
      ++f.timed;
      complete(f);
    }
    void
    complete(frame_t &f) {
      if (!f.finished || f.published || f.timed != f.sent) return;
      f.published = true;
      ++stats_.all_shards_timed_frames;
      const auto tx = std::chrono::duration<double, std::milli>(f.last_tx - f.first_tx).count();
      span_t span { f.frame, tx, (std::int64_t(f.max_rx) - f.min_rx) * (1000.0 / 65536) };
      auto &peak = f.idr ? stats_.peak_idr : stats_.peak_regular;
      if (!peak || span.rx_ms - span.tx_ms > peak->rx_ms - peak->tx_ms) peak = span;
    }
    std::array<packet_t, 16384> packets_ {};
    mutable std::mutex mutex_;
    std::optional<clock::time_point> first_submit_, last_evicted_submit_;
    std::array<frame_t, 512> frames_ {};
    std::uint64_t newest_ {}, last_report_seq_ {};
    std::optional<std::uint32_t> last_rts_;
    clock::time_point next_log_ {};
    std::atomic<std::int64_t> next_observation_ { 0 };
    stats_t stats_;
  };
}  // namespace streaming
