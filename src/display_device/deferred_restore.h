#pragma once

#include <atomic>
#include <memory>
#include <string>

namespace display_device {
  // HTTP preparation, RTSP and the restore worker share one pending decision.
  // The pointer is also its identity: an old worker cannot consume a newer request.
  class deferred_restore_t {
  public:
    enum class source_e { handshake, session_exit, both };

    struct request_t {
      source_e source;
      std::string stopped_instance;

      bool handshake() const { return source != source_e::session_exit; }
      bool session_exit() const { return source != source_e::handshake; }
    };
    using token_t = std::shared_ptr<const request_t>;

    token_t load() const { return pending_.load(); }
    void clear() { pending_.store(nullptr); }

    bool discard(token_t request) {
      return pending_.compare_exchange_strong(request, nullptr);
    }

    void watch_handshake() { publish(source_e::handshake); }

    void defer(const std::string &stopped_instance = {}) {
      publish(source_e::session_exit, stopped_instance);
    }

    // Video startup commits the layout. An earlier session exit can still
    // require restoration, just as a pause can leave a newer handshake pending.
    void cancel_handshake() { cancel(source_e::handshake); }
    void paused() { cancel(source_e::session_exit); }

  private:
    void publish(source_e source, const std::string &stopped_instance = {}) {
      auto current = load();
      for (;;) {
        auto merged = source;
        if (current && current->stopped_instance.empty()) {
          // Preserve an unconditional exit even if a stale Resume also failed.
          if (source == source_e::session_exit && current->session_exit()) return;
          // A stale Resume replaces its handshake with an instance check.
          // Only independently requested, unconditional restores can coexist.
          if (stopped_instance.empty() && current->source != source) merged = source_e::both;
        }
        auto next = std::make_shared<const request_t>(merged, stopped_instance);
        if (pending_.compare_exchange_weak(current, next)) return;
      }
    }

    void cancel(source_e source) {
      auto current = load();
      while (current && (current->source == source || current->source == source_e::both)) {
        token_t remaining;
        if (current->source == source_e::both) {
          const auto other = source == source_e::handshake ? source_e::session_exit : source_e::handshake;
          remaining = std::make_shared<const request_t>(other, std::string {});
        }
        if (pending_.compare_exchange_weak(current, remaining)) return;
      }
    }

    std::atomic<token_t> pending_;
  };
}  // namespace display_device
