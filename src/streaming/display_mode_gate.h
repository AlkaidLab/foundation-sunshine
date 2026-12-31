#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>

#include "src/utility.h"

namespace streaming {
  // A display can outlive its capture thread through encoder/image references.
  // Count the actual backend lifetimes, including probes and in-flight opens.
  class display_mode_gate_t {
  public:
    class capture_t {
    public:
      explicit capture_t(display_mode_gate_t &gate):
          gate(gate) {
        std::unique_lock lock(gate.mutex);
        gate.changed.wait(lock, [&] { return !gate.pending(); });
        ++gate.open;
      }

      capture_t(const capture_t &) = delete;
      capture_t &
      operator=(const capture_t &) = delete;

      ~capture_t() {
        std::lock_guard lock(gate.mutex);
        if (--gate.open == 0) gate.changed.notify_all();
      }

    private:
      display_mode_gate_t &gate;
    };

    bool
    pending() const {
      return requested.load(std::memory_order_acquire);
    }

    void
    wait_before_enumeration() {
      if (!pending()) return;
      std::unique_lock lock(mutex);
      changed.wait(lock, [&] { return !pending(); });
    }

    std::uint64_t
    generation() const {
      return mode_attempts.load(std::memory_order_acquire);
    }

    // The display session mutex serializes writers. A timeout must never give
    // permission to change modes while a backend is still attached.
    template <class Apply>
    bool
    try_change(std::chrono::milliseconds timeout, Apply &&apply) {
      std::unique_lock lock(mutex);
      requested.store(true, std::memory_order_release);
      auto resume = util::fail_guard([this] {
        requested.store(false, std::memory_order_release);
        changed.notify_all();
      });
      if (!changed.wait_for(lock, timeout, [&] { return open == 0; })) return false;
      // Even a failed write can leave a new desktop size if readback or
      // rollback fails. An empty result means we never reached the write.
      const std::optional<bool> result = apply();
      if (result.has_value()) ++mode_attempts;
      return result.value_or(false);
    }

  private:
    std::mutex mutex;
    std::condition_variable changed;
    std::atomic_bool requested { false };
    std::atomic_uint64_t mode_attempts { 0 };
    unsigned open = 0;
  };

  inline display_mode_gate_t display_mode_gate;
}  // namespace streaming
