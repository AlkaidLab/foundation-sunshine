/**
 * @file src/video_frame_event.h
 * @brief Latest captured frame with an interruptible repeat deadline.
 */
#pragma once

#include "thread_safe.h"

#include <stop_token>

#ifdef _WIN32
  #include <windows.h>
#endif

namespace video {
  template <class T>
  class frame_event_t: private safe::event_t<T> {
    using base = safe::event_t<T>;
    using clock = std::chrono::steady_clock;

  public:
    using base::peek;
    using base::pop;
    using base::running;

    [[nodiscard]] auto
    stop_on(std::stop_token token) {
      return std::stop_callback(token, [this] { stop(); });
    }

#ifdef _WIN32
    explicit frame_event_t(bool precise) {
      if (precise) {
        ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_MODIFY_STATE | SYNCHRONIZE);
      }
    }

    ~frame_event_t() {
      if (ready) CloseHandle(ready);
      if (timer) CloseHandle(timer);
    }

    void
    raise(T frame) {
      base::raise(std::move(frame));
      if (ready) SetEvent(ready);
    }

    void
    stop() {
      base::stop();
      if (ready) SetEvent(ready);
    }
#else
    explicit frame_event_t(bool) {}
    using base::raise;
    using base::stop;
#endif

    typename base::status_t
    pop_until(clock::time_point deadline) {
#ifdef _WIN32
      // A timed condition-variable wait can round up to a 15.6 ms tick.
      // Wait on both handles so a capture or shutdown interrupts the timer.
      if (ready && timer) {
        const HANDLE handles[] { ready, timer };
        while (running() && !peek()) {
          const auto remaining = deadline - clock::now();
          if (remaining <= clock::duration::zero()) break;
          using ticks = std::chrono::duration<LONGLONG, std::ratio<1, 10000000>>;
          LARGE_INTEGER due;
          due.QuadPart = -std::chrono::ceil<ticks>(remaining).count();
          if (!SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) break;
          const auto result = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
          // A previous frame may already have been consumed before its signal.
          if (result != WAIT_OBJECT_0) break;
        }
      }
#endif
      if (peek()) return pop(clock::duration::zero());
      const auto remaining = deadline - clock::now();
      return remaining > clock::duration::zero() ? pop(remaining) : typename base::status_t {};
    }

#ifdef _WIN32
  private:
    HANDLE ready {};
    HANDLE timer {};
#endif
  };
}  // namespace video
