#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>

namespace streaming {
  // A display release can only keep or restore the desktop. An abandoned
  // preparation also needs to dismiss the launch splash.
  enum class display_release_e { abandoned, pause, restore };

  // ANNOUNCE does not grant another complete idle timeout to the first
  // video ping or USB reader if the ticket has nearly exhausted its budget.
  inline std::chrono::milliseconds
  remaining_handshake_time(std::chrono::steady_clock::time_point deadline,
                           std::chrono::milliseconds idle_timeout,
                           std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) {
    if (deadline <= now) return std::chrono::milliseconds::zero();
    return std::min(idle_timeout, std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now));
  }

  struct display_lease_t {
    // Keep the privacy token live even between HTTP admission and ticket binding.
    std::shared_ptr<std::atomic_bool> privacy;

    // A continuous stretch without a working video channel has a fixed budget.
    // Overlapping clients cannot keep an abandoned desktop alive by taking turns.
    using clock = std::chrono::steady_clock;
    clock::time_point
    handshake_deadline(clock::time_point now, clock::duration budget) {
      std::lock_guard lock { window_mutex_ };
      if (ready_count_ != 0) return now + budget;
      if (deadline_ == clock::time_point::max()) {
        deadline_ = std::min(now, last_disconnect_) + budget;
      }
      return deadline_;
    }

    void
    video_connected() {
      std::lock_guard lock { window_mutex_ };
      ++ready_count_;
      deadline_ = clock::time_point::max();
    }

    // Called after joining the video thread, including when another ANNOUNCE
    // already started threads but has not yet established its own channel.
    void
    video_ended(std::uint64_t stop_order, display_release_e on_last_video) {
      if (!stop_order) return;
      std::lock_guard lock { window_mutex_ };
      if (stop_order > latest_stop_) {
        latest_stop_ = stop_order;
        action_ = on_last_video;
      }
      if (--ready_count_ != 0) return;
      // An existing pending ticket can bridge the disconnect to a later
      // request. That request must not restart the full no-video timeout.
      last_disconnect_ = clock::now();
    }

    // Only read by the deleter after the final reference has gone away.
    display_release_e
    on_release() const {
      return privacy && action_ == display_release_e::pause ? display_release_e::restore : action_;
    }

  private:
    std::uint64_t latest_stop_ {};
    display_release_e action_ { display_release_e::abandoned };
    std::mutex window_mutex_;
    unsigned ready_count_ {};
    clock::time_point deadline_ { clock::time_point::max() };
    clock::time_point last_disconnect_ { clock::time_point::max() };
  };

  class stream_lifecycle_t {
  public:
    using lease_t = std::shared_ptr<display_lease_t>;

    // Never wait for HTTP (display preparation or application commands) on
    // the RTSP executor. A deferred cleanup gets the next turn before a retry.
    bool
    begin_prepare() {
      std::lock_guard lock { mutex_ };
      if (preparing_ || queued_ || shutting_down_) return false;
      preparing_ = true;
      return true;
    }

    // A session leaves the RTSP slot table before join, and the last ticket
    // may have expired before its cleanup runs. Tray actions must wait for both.
    bool
    display_busy() const {
      std::lock_guard lock { mutex_ };
      return preparing_ || outstanding_ || queued_ || shutting_down_;
    }

    // A remote shortcut may operate on an auxiliary display only while
    // the current stream owns a stable display generation.
    bool
    display_stable() const {
      std::lock_guard lock { mutex_ };
      return !preparing_ && !queued_ && !shutting_down_ && !current_.expired();
    }

    // Reserve before posting to Asio. Even an accepted /cancel that has not
    // run yet excludes a successor. Each queued operation owns its own slot.
    void
    queue_cleanup() {
      std::lock_guard lock { mutex_ };
      ++queued_;
    }

    bool
    end_prepare() {
      std::lock_guard lock { mutex_ };
      preparing_ = false;
      return queued_ != 0;
    }

    bool
    can_clean() const {
      std::lock_guard lock { mutex_ };
      return !preparing_;
    }

    void
    end_cleanup() {
      std::lock_guard lock { mutex_ };
      --queued_;
    }

    void
    shutdown() {
      std::lock_guard lock { mutex_ };
      shutting_down_ = true;
    }

    bool
    stopping() const {
      std::lock_guard lock { mutex_ };
      return shutting_down_;
    }

    // Access to the weak owner and generation is exclusive to the admitted
    // HTTP preparation or the reserved RTSP cleanup. No registry lock is needed.
    lease_t current() const { return current_.lock(); }

    // A weak_ptr expires before its deleter can enqueue the terminal action.
    // Do not advance the generation during that gap or when prune() just
    // released the last ticket inside an already admitted HTTP request.
    bool awaiting_release() const {
      std::lock_guard lock { mutex_ };
      return outstanding_ && current_.expired();
    }

    template<class Released>
    lease_t
    begin_display(Released released) {
      const auto generation = ++generation_;
      // A ticket can be erased while the registry mutex is held. Only enqueue
      // work here, including for implicit expiry in size(), claim or registration.
      auto lease = lease_t(new display_lease_t, [generation, released = std::move(released)](auto *owner) {
        const auto action = owner->on_release();
        delete owner;
        released(generation, action);
      });
      std::lock_guard lock { mutex_ };
      outstanding_ = true;
      current_ = lease;
      return lease;
    }

    bool
    consume_release(std::uint64_t generation) {
      if (generation != generation_ || !current_.expired()) return false;
      invalidate();
      return true;
    }

    void
    invalidate() {
      std::lock_guard lock { mutex_ };
      ++generation_;
      outstanding_ = false;
      current_.reset();
    }

  private:
    mutable std::mutex mutex_;
    bool preparing_ {};
    bool shutting_down_ {};
    unsigned queued_ {};
    bool outstanding_ {};
    std::weak_ptr<display_lease_t> current_;
    std::uint64_t generation_ {};
  };
}  // namespace streaming
