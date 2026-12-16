#pragma once

#include <cstdint>
#include <optional>
#include <utility>

#include "session_lifecycle.h"

namespace stream::session {
  // Owned by the RTSP executor. The last accepted stop of a ready video
  // wins even when join walks the session table in a different order.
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
    video_ended(std::uint64_t stop_order, bool auto_stop, bool terminate_app, std::uint64_t run_id) {
      // An attempt that never delivered video has order zero.
      if (stop_order <= latest_stop_) return;
      latest_stop_ = stop_order;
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
    std::uint64_t latest_stop_ {};
    std::optional<stop_t> pending_;
  };
}  // namespace stream::session
