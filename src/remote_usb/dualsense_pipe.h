#pragma once
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <deque>
#include <stdexcept>
#include <unordered_map>
#include <vector>
namespace remote_usb {
  // Per-tunnel, single io_context thread. Only instantiated on an explicit
  // dualsense_v1 request. Never parse the normal byte-stream tunnel.
  struct dualsense_pipe {
    using B = std::vector<uint8_t>;
    using C = std::chrono::steady_clock;
    using T = C::time_point;
    static unsigned
    get(const B &b, size_t i) {
      return (unsigned(b.at(i)) << 24) | (unsigned(b.at(i + 1)) << 16) | (unsigned(b.at(i + 2)) << 8) | b.at(i + 3);
    }
    static void
    put(B &b, size_t i, unsigned x) {
      for (int j = 3; j >= 0; --j) {
        b.at(i + j) = uint8_t(x);
        x >>= 8;
      }
    }

    enum RequestKind { direct,
      first_report,
      prefetch_read,
      pipelined_out,
      verify_out,
      discard_late };
    struct Pending {
      bool in;
      RequestKind kind;
      T time;
      unsigned epoch;
      unsigned frame;
    };
    std::unordered_map<unsigned, Pending> pending;
    std::unordered_map<unsigned, unsigned> unlinks;
    struct Queued {
      B bytes;
      unsigned epoch;
    };
    struct Ack {
      B completion;
      std::vector<B> late_unlinks;
    };
    std::deque<B> toWin, toPad;
    std::deque<Queued> deferred;
    std::deque<Ack> heldAck;
    std::deque<unsigned> readers;
    // Reserve one slot per outstanding prefetch so a burst never evicts an edge.
    static constexpr unsigned edge_limit = 32;
    std::deque<B> edges;
    unsigned playback_epoch = 0;
    void
    forget_idle_edges(T now) {
      if (readers.empty() && now - last_delivery > std::chrono::milliseconds(100)) edges.clear();
    }
    void
    deliver(B b) {
      last_delivery = C::now();
      put(b, 4, readers.front());
      readers.pop_front();
      delivered.assign(b.begin() + 48, b.end());
      toWin.push_back(std::move(b));
    }
    B tx, rx, pattern, delivered;
    bool haveReq = false, imported = false, active = false, broken = false;
    unsigned serial = 0x60000000, reads = 0, outs = 0;
    static constexpr unsigned limit = 10;
    T demand {}, last_delivery {};
    bool playback_ready = false;
    bool direct_reads = false;
    // Keep direction information long enough to consume a racing RET_SUBMIT.
    std::deque<std::pair<unsigned, bool>> cancelled;
    bool
    can_read(bool local) const {
      return !passthrough || (local ? toPad : toWin).empty();
    }
    void
    fallback_reads() {
      direct_reads = true;
      edges.clear();
      for (auto &[id, request] : pending)
        if (request.kind == prefetch_read) request.kind = discard_late;
      reads = 0;
      while (!readers.empty()) {
        put(pattern, 4, readers.front());
        readers.pop_front();
        submit(pattern, direct);
      }
    }
    // Never close the entire USB device for a missing speculative reply.
    void
    expire(T now) {
      bool stale_reads = false;
      for (auto &[id, request] : pending) {
        if (now - request.time <= std::chrono::milliseconds(900)) continue;
        if (request.kind == prefetch_read) stale_reads = true;
        if (request.kind == verify_out) {
          B failed(48);
          put(failed, 4, id);
          put(failed, 28, request.frame);
          toWin.push_back(completion(failed, false));
          request.kind = discard_late;
          --outs;
          broken = true;
          playback_ready = false;
        }
        if (request.kind == pipelined_out) {
          request.kind = discard_late;
          --outs;
          broken = true;
        }
      }
      if (stale_reads) fallback_reads();
      if (broken) drain();
    }
    // Only inspect the queue between writes. While asio owns the front
    // buffer it cannot be removed, even after a timeout was reported.
    void
    prepare_device_write(T now) {
      if (passthrough || toPad.empty()) return;
      // The previous async write can finish between timer ticks.
      expire(now);
      while (!toPad.empty()) {
        const auto &b = toPad.front();
        if (b.size() < 48 || get(b, 0) != 1) break;
        auto it = pending.find(get(b, 4));
        if (it == pending.end() || it->second.kind != discard_late) break;
        // No response can arrive for a request we never sent.
        pending.erase(it);
        toPad.pop_front();
      }
    }
    void
    submit(B b, RequestKind kind, unsigned epoch = 0) {
      if (pending.size() >= 256 || !pending.emplace(get(b, 4), Pending { get(b, 12) == 1, kind, C::now(), epoch, get(b, 28) }).second)
        throw std::runtime_error("duplicate or excessive USB requests");
      // Only ISO OUT. USB/IP setup bytes are otherwise unused for this endpoint.
      if (kind == pipelined_out) {
        put(b, 40, 0x44533501);
        put(b, 44, 0);
      }
      toPad.push_back(std::move(b));
    }
    void
    prefetch() {
      if (pattern.empty() || (readers.empty() && C::now() - demand > std::chrono::milliseconds(40))) return;
      while (reads < 10 && reads + edges.size() < edge_limit) {
        if (serial >= 0x70000000) throw std::runtime_error("id wrap");
        put(pattern, 4, serial++);
        submit(pattern, prefetch_read);
        ++reads;
      }
    }
    static bool
    iso(const B &b) {
      if (b.size() != 4048 || get(b, 12) || get(b, 16) != 1 || get(b, 24) != 3840 || get(b, 32) != 10) return false;
      for (unsigned i = 0; i < 10; i++)
        if (get(b, 3888 + 16 * i) != 384 * i || get(b, 3892 + 16 * i) != 384) return false;
      return true;
    }
    static B
    completion(const B &b, bool success) {
      B r(208);
      put(r, 0, 3);
      put(r, 4, get(b, 4));
      put(r, 20, success ? 0 : unsigned(-5));
      put(r, 24, success ? 3840 : 0);
      put(r, 28, get(b, 28));
      put(r, 32, 10);
      put(r, 36, success ? 0 : 10);
      for (unsigned i = 0; i < 10; i++) {
        put(r, 48 + 16 * i, 384 * i);
        put(r, 52 + 16 * i, 384);
        put(r, 56 + 16 * i, success ? 384 : 0);
        put(r, 60 + 16 * i, success ? 0 : unsigned(-5));
      }
      return r;
    }
    void
    flushCredit() {
      // Hold the last two Windows completions instead of holding two
      // unsubmitted URBs. Total physically outstanding never exceeds limit.
      unsigned reserve = 2;
      auto wait = outs > limit - reserve ? outs - (limit - reserve) : 0;
      while (!heldAck.empty() && (broken || heldAck.size() > wait)) {
        auto ack = std::move(heldAck.front());
        auto &b = ack.completion;
        heldAck.pop_front();
        if (broken) {
          put(b, 20, unsigned(-5));
          put(b, 24, 0);
          put(b, 36, 10);
          for (unsigned i = 0; i < 10; ++i) {
            put(b, 56 + 16 * i, 0);
            put(b, 60 + 16 * i, unsigned(-5));
          }
        }
        toWin.push_back(std::move(b));
        for (auto &unlink : ack.late_unlinks) toWin.push_back(std::move(unlink));
      }
    }
    void
    drain() {
      flushCredit();
      while (!deferred.empty() && (broken || outs < limit)) {
        auto [b, epoch] = std::move(deferred.front());
        deferred.pop_front();
        if (!get(b, 16)) {
          submit(std::move(b), direct);
          continue;
        }
        // Verification uses the same hardware budget as early acknowledgments.
        if ((!playback_ready || epoch != playback_epoch) && !broken) {
          ++outs;
          submit(std::move(b), verify_out, epoch);
          continue;
        }
        auto reply = completion(b, !broken);
        if (!broken) {
          submit(std::move(b), pipelined_out);
          ++outs;
        }
        heldAck.push_back({ std::move(reply), {} });
        flushCredit();
      }
    }
    void
    command(B b) {
      auto id = get(b, 4);
      std::erase_if(cancelled, [id](const auto &item) { return item.first == id; });
      if (id >= 0x60000000 && id < 0x70000000) throw std::runtime_error("reserved id");
      if (get(b, 0) == 2) {
        auto target = get(b, 20);
        // The retained completion owns the reply order even if hardware
        // has already completed this batch out of order.
        for (auto &ack : heldAck) {
          if (get(ack.completion, 4) != target) continue;
          if (ack.late_unlinks.size() >= 16) throw std::runtime_error("too many late unlinks");
          B reply(48);
          put(reply, 0, 4);
          put(reply, 4, id);
          put(reply, 20, unsigned(-2));
          ack.late_unlinks.push_back(std::move(reply));
          return;
        }
        auto it = std::find(readers.begin(), readers.end(), target);
        auto jt = std::find_if(deferred.begin(), deferred.end(), [&](auto &x) { return get(x.bytes, 4) == target; });
        auto p = pending.find(target);
        if (it != readers.end() || jt != deferred.end() || (p != pending.end() && p->second.kind == pipelined_out)) {
          bool cancel = it != readers.end() || jt != deferred.end();
          if (it != readers.end()) readers.erase(it);
          if (jt != deferred.end()) deferred.erase(jt);
          B r(48);
          put(r, 0, 4);
          put(r, 4, id);
          put(r, 20, cancel ? unsigned(-104) : unsigned(-2));
          toWin.push_back(std::move(r));
        }
        else {
          if (unlinks.size() >= 256) throw std::runtime_error("too many unlinks");
          unlinks.emplace(id, target);
          toPad.push_back(std::move(b));
        }
        return;
      }
      if (imported && get(b, 12) == 1 && get(b, 16) == 4 && get(b, 24) == 64 && b.size() == 48) {
        auto now = C::now();
        forget_idle_edges(now);
        demand = now;
        if (direct_reads) {
          submit(std::move(b), direct);
          return;
        }
        if (!active) {
          submit(std::move(b), first_report);
          return;
        }
        if (readers.size() >= 16) throw std::runtime_error("too many reads");
        readers.push_back(id);
        pattern = std::move(b);
        if (!edges.empty()) {
          deliver(std::move(edges.front()));
          edges.pop_front();
        }
        prefetch();
        return;
      }
      if (imported && active && iso(b)) {
        // The exporter can lose its ISO bridge after the TLS handshake when
        // mixed interface claiming fails. Prove playback before issuing credit.
        if (deferred.size() >= 8) throw std::runtime_error("too many writes");
        deferred.push_back({ std::move(b), playback_epoch });
        drain();
        return;
      }
      if (!get(b, 16) && (b[40] & 0x60) == 0 &&
          (b[41] == 9 || (b[41] == 11 && b[44] == 1))) {
        playback_ready = false;
        ++playback_epoch;
      }
      // Read-only queries (volume etc.) can pass the OUT backlog.
      // For a configuration/interface change, submit previous writes first.
      if (!get(b, 16) && (b[40] & 0x60) == 0 && (b[41] == 11 || b[41] == 9) && !deferred.empty()) {
        if (deferred.size() >= 8) throw std::runtime_error("too many barriers");
        deferred.push_back({ std::move(b), playback_epoch });
        return;
      }
      submit(std::move(b), direct);
    }

    void
    response(B b) {
      auto id = get(b, 4);
      if (get(b, 0) == 4) {
        auto it = unlinks.find(id);
        if (it != unlinks.end()) {
          if (get(b, 20) == unsigned(-104)) {
            auto target = pending.find(it->second);
            if (target != pending.end()) {
              if (cancelled.size() == 64) cancelled.pop_front();
              cancelled.emplace_back(target->first, target->second.in);
              bool verification = target->second.kind == verify_out;
              pending.erase(target);
              if (verification) {
                --outs;
                drain();
              }
            }
          }
          unlinks.erase(it);
        }
        toWin.push_back(std::move(b));
        return;
      }
      const auto cancelled_it = std::find_if(cancelled.begin(), cancelled.end(), [id](auto item) { return item.first == id; });
      if (cancelled_it != cancelled.end()) {
        cancelled.erase(cancelled_it);
        return;
      }
      auto p = pending.at(id);
      pending.erase(id);
      if (p.kind == discard_late) return;
      if (p.kind == pipelined_out || p.kind == verify_out) {
        bool ok = b.size() == 208 && !get(b, 20) && get(b, 24) == 3840 && get(b, 32) == 10 && !get(b, 36);
        for (unsigned i = 0; ok && i < 10; i++) ok = get(b, 56 + 16 * i) == 384 && !get(b, 60 + 16 * i);
        if (p.kind == verify_out) {
          --outs;
          if (!ok) {
            broken = true;
            playback_ready = false;
          }
          else if (!broken && p.epoch == playback_epoch) {
            playback_ready = true;
          }
          toWin.push_back(std::move(b));
          drain();
          return;
        }
        --outs;
        if (!ok) broken = true;
        drain();
        return;
      }
      if (p.kind == first_report || p.kind == prefetch_read) {
        bool report = b.size() == 112 && !get(b, 20) && b[48] == 1;
        if (p.kind == prefetch_read) {
          --reads;
          if (report) {
            forget_idle_edges(C::now());
            if (readers.empty()) {
              // Never replay a stale stick-only sample. Compare with the tail,
              // not the last delivered state: a release can follow a queued press.
              if (C::now() - last_delivery <= std::chrono::milliseconds(100)) {
                auto first = b.begin() + 56;
                const bool changed = !edges.empty() ? !std::equal(first, first + 3, edges.back().begin() + 56) :
                                                      delivered.size() != 64 || !std::equal(first, first + 3, delivered.begin() + 8);
                if (changed)
                  edges.push_back(std::move(b));
              }
            }
            else if (delivered.size() != 64 || !std::equal(delivered.begin(), delivered.end(), b.begin() + 48)) {
              deliver(std::move(b));
            }
            prefetch();
            return;
          }
          if (!reads && readers.size() > 1) {
            put(b, 4, readers.front());
            readers.pop_front();
            toWin.push_back(std::move(b));
            fallback_reads();
            return;
          }
          if (readers.empty()) return;
          put(b, 4, readers.front());
          readers.pop_front();
        }
        if (report) {
          delivered.assign(b.begin() + 48, b.end());
          last_delivery = C::now();
          active = true;
        }
      }
      toWin.push_back(std::move(b));
    }
    bool passthrough = false;
    void
    feed(bool local, const uint8_t *bytes, size_t n) {
      if (toWin.size() >= 128 || toPad.size() >= 128) throw std::runtime_error("USB queue limit");
      if (passthrough) {
        (local ? toPad : toWin).emplace_back(bytes, bytes + n);
        return;
      }
      auto &a = local ? tx : rx;
      a.insert(a.end(), bytes, bytes + n);
      bool &flag = local ? haveReq : imported;
      if (!flag) {
        if (a.size() < 8) return;
        unsigned op = get(a, 0) & 65535;
        if (op != (local ? 0x8003u : 3u) || get(a, 4) || (!local && a.size() >= 320 && get(a, 308) != 0x054c0ce6)) {
          passthrough = true;
          if (!tx.empty()) toPad.push_back(std::move(tx));
          if (!rx.empty()) toWin.push_back(std::move(rx));
          return;
        }
        size_t len = local ? 40 : 320;
        if (a.size() < len) return;

        (local ? toPad : toWin).emplace_back(a.begin(), a.begin() + len);
        a.erase(a.begin(), a.begin() + len);
        flag = true;
      }
      while (a.size() >= 48) {
        auto op = get(a, 0), cnt = get(a, 32), len = get(a, 24);
        if (cnt == 0xffffffffu) cnt = 0;
        size_t total = 48;
        if (op == (local ? 1 : 3)) {
          if (cnt > 1024 || len > 1048576) throw std::runtime_error("length");
          total += 16 * cnt;
          bool payload = !get(a, 12);
          if (!local) {
            auto id = get(a, 4);
            auto late = std::find_if(cancelled.begin(), cancelled.end(), [id](auto item) { return item.first == id; });
            payload = late != cancelled.end() ? late->second : pending.at(id).in;
          }
          if (payload) total += len;
        }
        else if (op != (local ? 2 : 4))
          throw std::runtime_error("opcode");
        if (a.size() < total) break;
        B b(a.begin(), a.begin() + total);
        a.erase(a.begin(), a.begin() + total);
        if (local)
          command(std::move(b));
        else
          response(std::move(b));
        if (toWin.size() > 128 || toPad.size() > 128) throw std::runtime_error("queue");
      }
      expire(C::now());
    }
  };
}  // namespace remote_usb
