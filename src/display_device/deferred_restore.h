#pragma once

#include <atomic>
#include <memory>
#include <string>
#include <utility>

namespace display_device {
  // HTTP preparation, RTSP and the restore worker share one pending decision.
  // The pointer is also its identity: an old worker cannot consume a newer request.
  class deferred_restore_t {
  public:
    struct request_t {
      std::string stopped_instance;
      bool handshake;
    };
    using token_t = std::shared_ptr<const request_t>;

    token_t load() const { return pending_.load(); }
    void clear() { pending_.store(nullptr); }

    bool discard(token_t request) {
      return pending_.compare_exchange_strong(request, nullptr);
    }

    void watch_handshake() {
      publish({ {}, true });
    }

    void defer(std::string stopped_instance = {}) {
      publish({ std::move(stopped_instance), false });
    }

    // Only successful video startup commits a prepared layout. A failed
    // ANNOUNCE and a retry using another ticket leave the rollback armed.
    void cancel_handshake() {
      auto current = load();
      if (current && current->handshake) discard(current);
    }

    // A previous stream can still be joining when HTTP prepares a new layout.
    void paused() {
      auto current = load();
      if (current && !current->handshake) discard(current);
    }

  private:
    void publish(request_t request) {
      const auto next = std::make_shared<const request_t>(std::move(request));
      auto current = load();
      // Never narrow an unconditional restore requested by a session exit.
      while (!current || current->handshake || !current->stopped_instance.empty()) {
        if (pending_.compare_exchange_weak(current, next)) return;
      }
    }

    std::atomic<token_t> pending_;
  };
}  // namespace display_device
