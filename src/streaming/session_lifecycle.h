#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>

namespace stream::session {
  enum class stop_reason_e : int {
    none,
    control_disconnect,
    control_timeout,
    protocol_error,
    video_ended,
    audio_ended,
    client_cancel,
    host_terminate,
  };

  enum class state_e : int {
    STOPPED,  ///< The session is stopped
    STOPPING,  ///< The session is stopping
    STARTING,  ///< The session is starting
    RUNNING,  ///< The session is running
  };

  struct lifecycle_snapshot_t {
    state_e state;
    stop_reason_e stop_reason;
    bool video_ready;
    std::uint64_t video_stop_order;  // Zero for control sessions and unsuccessful handshakes.
  };

  class lifecycle_t {
  public:
    explicit lifecycle_t(state_e initial_state = state_e::STOPPED) noexcept:
        _state(initial_state) {}

    state_e
    state() const noexcept {
      return _state.load(std::memory_order_acquire);
    }

    void
    set_state(state_e state) {
      std::lock_guard lock(_mutex);
      _state.store(state, std::memory_order_release);
    }

    bool
    mark_video_ready() {
      std::lock_guard lock(_mutex);
      if (_state.load(std::memory_order_relaxed) != state_e::RUNNING || _video_ready) return false;
      _video_ready = true;
      return true;
    }

    bool
    request_stop(stop_reason_e reason) {
      std::lock_guard lock(_mutex);
      if (_state.load(std::memory_order_relaxed) != state_e::RUNNING) {
        return false;
      }

      // Serialize readiness with the first accepted stop. The counter orders
      // those stops across sessions, independently of the RTSP join order.
      if (_video_ready) {
        static std::atomic<std::uint64_t> next_order { 1 };
        _video_stop_order = next_order.fetch_add(1, std::memory_order_relaxed);
      }
      _stop_reason = reason;
      _state.store(state_e::STOPPING, std::memory_order_release);
      return true;
    }

    lifecycle_snapshot_t
    snapshot() const {
      std::lock_guard lock(_mutex);
      return {
        _state.load(std::memory_order_relaxed),
        _stop_reason,
        _video_ready,
        _video_stop_order,
      };
    }

  private:
    mutable std::mutex _mutex;
    std::atomic<state_e> _state;
    bool _video_ready {};
    std::uint64_t _video_stop_order {};
    stop_reason_e _stop_reason { stop_reason_e::none };
  };
}  // namespace stream::session
