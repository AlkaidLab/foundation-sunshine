#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>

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
      return applied.load(std::memory_order_acquire);
    }

    // The display session mutex serializes writers. A timeout must never give
    // permission to change modes while a backend is still attached.
    template <class Apply>
    bool
    try_change(std::chrono::milliseconds timeout, Apply &&apply) {
      std::unique_lock lock(mutex);
      requested.store(true, std::memory_order_release);
      struct resume_t {
        display_mode_gate_t &gate;
        ~resume_t() {
          gate.requested.store(false, std::memory_order_release);
          gate.changed.notify_all();
        }
      } resume { *this };
      if (!changed.wait_for(lock, timeout, [&] { return open == 0; })) return false;
      if (!apply()) return false;
      ++applied;
      return true;
    }

  private:
    std::mutex mutex;
    std::condition_variable changed;
    std::atomic_bool requested { false };
    std::atomic_uint64_t applied { 0 };
    unsigned open = 0;
  };

  inline display_mode_gate_t display_mode_gate;
}  // namespace streaming
