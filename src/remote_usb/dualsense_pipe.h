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
    };
    std::unordered_map<unsigned, Pending> pending;
    std::unordered_map<unsigned, unsigned> unlinks;
    std::deque<B> toWin, toPad, deferred, heldAck;
    std::deque<unsigned> readers;
    B tx, rx, pattern, delivered;
    bool haveReq = false, imported = false, active = false, broken = false;
    unsigned serial = 0x60000000, reads = 0, outs = 0;
    static constexpr unsigned limit = 10;
    T demand {};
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
        if (request.kind == pipelined_out) {
          request.kind = discard_late;
          --outs;
          broken = true;
        }
      }
      if (stale_reads) fallback_reads();
      if (broken) drain();
    }
    unsigned accepted = 0, full = 0;
    void
    submit(B b, RequestKind kind) {
      if (pending.size() >= 256 || !pending.emplace(get(b, 4), Pending { get(b, 12) == 1, kind, C::now() }).second)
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
      while (reads < 10) {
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
        auto b = std::move(heldAck.front());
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
      }
    }
    void
    drain() {
      flushCredit();
      while (!deferred.empty() && (broken || outs < limit)) {
        B b = std::move(deferred.front());
        deferred.pop_front();
        if (!get(b, 16)) {
          submit(std::move(b), direct);
          continue;
        }
        auto reply = completion(b, !broken);
        if (!broken) {
          submit(std::move(b), pipelined_out);
          ++accepted;
          ++outs;
        }
        heldAck.push_back(std::move(reply));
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
        auto it = std::find(readers.begin(), readers.end(), target);
        auto jt = std::find_if(deferred.begin(), deferred.end(), [&](auto &x) { return get(x, 4) == target; });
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
        demand = C::now();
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
        prefetch();
        return;
      }
      if (imported && active && iso(b)) {
        // The exporter can lose its ISO bridge after the TLS handshake when
        // mixed interface claiming fails. Prove playback before issuing credit.
        if (!playback_ready && !broken) {
          submit(std::move(b), verify_out);
          return;
        }
        if (deferred.size() >= 8) throw std::runtime_error("too many writes");
        deferred.push_back(std::move(b));
        drain();
        return;
      }
      if (!get(b, 16) && (b[40] & 0x60) == 0 &&
          (b[41] == 9 || (b[41] == 11 && b[44] == 1))) {
        playback_ready = false;
        for (auto &[seq, req] : pending)
          if (req.kind == verify_out) req.kind = direct;
      }
      // Read-only queries (volume etc.) can pass the OUT backlog.
      // For a configuration/interface change, submit previous writes first.
      if (!get(b, 16) && (b[40] & 0x60) == 0 && (b[41] == 11 || b[41] == 9) && !deferred.empty()) {
        if (deferred.size() >= 8) throw std::runtime_error("too many barriers");
        deferred.push_back(std::move(b));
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
              pending.erase(target);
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
          if (ok) playback_ready = true;
          toWin.push_back(std::move(b));
          return;
        }
        --outs;
        if (ok)
          ++full;
        else
          broken = true;
        drain();
        return;
      }
      if (p.kind == first_report || p.kind == prefetch_read) {
        bool report = b.size() == 112 && !get(b, 20) && b[48] == 1;
        if (p.kind == prefetch_read) {
          --reads;
          if (report)
            prefetch();
          else if (!reads && readers.size() > 1) {
            put(b, 4, readers.front());
            readers.pop_front();
            toWin.push_back(std::move(b));
            fallback_reads();
            return;
          }
          if (readers.empty()) return;
          if (report && delivered.size() == 64 && std::equal(delivered.begin(), delivered.end(), b.begin() + 48)) return;
          put(b, 4, readers.front());
          readers.pop_front();
        }
        if (report) {
          delivered.assign(b.begin() + 48, b.end());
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
