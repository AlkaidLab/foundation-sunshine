/**
 * @file src/video_frame_event.h
 * @brief Latest captured frame with an interruptible repeat deadline.
 */
#pragma once

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <stop_token>
#include <utility>

#ifdef _WIN32
  #include <windows.h>
#endif

namespace video {
  template <class T>
  class frame_event_t {
    using clock = std::chrono::steady_clock;

  public:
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
#else
    explicit frame_event_t(bool) {}
#endif

    void
    raise(T frame) {
      std::lock_guard lock(mutex);
      if (!active) return;
      latest = std::move(frame);
      signal();
    }

    void
    stop() {
      std::lock_guard lock(mutex);
      active = false;
      signal();
    }

    // The request stays in its own mailbox. Pair notification with the
    // predicate check under the same lock, without replacing a queued image.
    void
    wake() {
      std::lock_guard lock(mutex);
      signal();
    }

    bool
    running() const {
      std::lock_guard lock(mutex);
      return active;
    }

    bool
    peek() const {
      std::lock_guard lock(mutex);
      return active && latest.has_value();
    }

    std::optional<T>
    pop(clock::duration wait) {
      return pop_until(clock::now() + wait);
    }

    template <class Interrupted>
    std::optional<T>
    pop_until(clock::time_point deadline, Interrupted interrupted) {
      std::unique_lock lock(mutex);
      auto done = [&] { return !active || latest || interrupted(); };
#ifdef _WIN32
      // A timed condition-variable wait can round up to a 15.6 ms tick.
      if (ready && timer) {
        const HANDLE handles[] { ready, timer };
        while (!done()) {
          const auto remaining = deadline - clock::now();
          if (remaining <= clock::duration::zero()) break;
          using ticks = std::chrono::duration<LONGLONG, std::ratio<1, 10000000>>;
          LARGE_INTEGER due;
          due.QuadPart = -std::chrono::ceil<ticks>(remaining).count();
          if (!SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) break;
          lock.unlock();
          const auto result = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
          lock.lock();
          if (result != WAIT_OBJECT_0) break;
        }
      }
#endif
      if (!done() && clock::now() < deadline) cv.wait_until(lock, deadline, done);
      if (!active) return {};
      return std::exchange(latest, std::nullopt);
    }

    std::optional<T>
    pop_until(clock::time_point deadline) {
      return pop_until(deadline, [] { return false; });
    }

  private:
    void
    signal() {
      cv.notify_all();
#ifdef _WIN32
      if (ready) SetEvent(ready);
#endif
    }

    mutable std::mutex mutex;
    std::condition_variable cv;
    std::optional<T> latest;
    bool active = true;
#ifdef _WIN32
    HANDLE ready {};
    HANDLE timer {};
#endif
  };
}  // namespace video
