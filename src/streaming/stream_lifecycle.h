#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>

namespace streaming {
  // One display preparation can be shared by several tickets and video sessions.
  // An abandoned preparation must never inherit the app termination preference.
  enum class display_release_e { abandoned, pause, restore, stop, terminate };

  struct display_lease_t {
    // Keep the privacy token live even between HTTP admission and ticket binding.
    std::shared_ptr<std::atomic_bool> privacy;
    std::atomic_bool video_ready {};
    display_release_e action { display_release_e::abandoned };

    // Only the last video join (on the RTSP executor) decides the disconnect
    // policy. An outstanding handshake can postpone, but cannot lose, this decision.
    void
    last_video_ended(bool app_running, bool auto_stop, bool terminate_app) {
      // ANNOUNCE starts the threads, but the client can still disappear before
      // the initial video ping (or the direct USB reader) ever arrives.
      if (!video_ready.load()) return;
      if (auto_stop) {
        action = terminate_app ? display_release_e::terminate : display_release_e::stop;
      }
      else {
        action = app_running ? display_release_e::pause : display_release_e::restore;
      }
    }
  };

  class stream_lifecycle_t {
  public:
    using lease_t = std::shared_ptr<display_lease_t>;

    // Never wait for HTTP (display preparation or application commands) on
    // the RTSP executor. A deferred cleanup gets the next turn before a retry.
    bool
    begin_prepare() {
      std::lock_guard lock { mutex_ };
      if (preparing_ || cleanup_reserved_) return false;
      preparing_ = true;
      return true;
    }

    bool
    preparing() const {
      std::lock_guard lock { mutex_ };
      return preparing_;
    }

    // True means the RTSP executor needs waking up to drain its cleanup queue.
    bool
    end_prepare() {
      std::lock_guard lock { mutex_ };
      preparing_ = false;
      return cleanup_reserved_;
    }

    bool
    reserve_cleanup() {
      std::lock_guard lock { mutex_ };
      cleanup_reserved_ = true;
      return !preparing_;
    }

    void
    end_cleanup() {
      std::lock_guard lock { mutex_ };
      cleanup_reserved_ = false;
    }

    // Access to the weak owner and generation is exclusive to the admitted
    // HTTP preparation or the reserved RTSP cleanup. No registry lock is needed.
    lease_t current() const { return current_.lock(); }

    template<class Released>
    lease_t
    begin_display(Released released) {
      const auto generation = ++generation_;
      // A ticket can be erased while the registry mutex is held. Only enqueue
      // work here, including for implicit expiry in size(), claim or registration.
      auto lease = lease_t(new display_lease_t, [generation, released = std::move(released)](auto *owner) {
        // A protected capture must uncover the local desktop even on pause.
        const auto action = owner->privacy && owner->action == display_release_e::pause ?
                              display_release_e::restore : owner->action;
        delete owner;
        released(generation, action);
      });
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
      ++generation_;
      current_.reset();
    }

  private:
    mutable std::mutex mutex_;
    bool preparing_ {};
    bool cleanup_reserved_ {};
    std::weak_ptr<display_lease_t> current_;
    std::uint64_t generation_ {};
  };
}  // namespace streaming
