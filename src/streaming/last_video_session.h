#pragma once

#include <cstdint>
#include <optional>
#include <utility>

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

  // Owned by the RTSP executor. Video joins, not display releases, select
  // the disconnect policy. Registered video threads (including a new one
  // waiting for its first PING) prevent consumption until they have joined.
  class last_video_session_t {
  public:
    struct stop_t {
      std::uint64_t terminate_run {};  // Zero closes control sessions only.
    };

    static bool
    automatic(stop_reason_e reason, bool enabled) {
      return enabled && reason != stop_reason_e::client_cancel && reason != stop_reason_e::host_terminate;
    }

    void
    video_ended(bool ready, bool auto_stop, bool terminate_app, std::uint64_t run_id) {
      // An unsuccessful attempt cannot create, replace or cancel a decision.
      // A successful successor always supplies its own decision before idle.
      if (!ready) return;
      pending_.reset();
      if (auto_stop) pending_ = stop_t { terminate_app ? run_id : 0 };
    }

    bool pending() const { return pending_.has_value(); }
    void cancel() { pending_.reset(); }

    std::optional<stop_t>
    take_if_idle(bool video_active, bool handshake_pending) {
      if (video_active || handshake_pending) return std::nullopt;
      return std::exchange(pending_, std::nullopt);
    }

  private:
    std::optional<stop_t> pending_;
  };
}  // namespace stream::session
