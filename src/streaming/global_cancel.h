#pragma once

#include <atomic>

namespace streaming {
  // Only the first request posts an RTSP task. A manual stop and application
  // termination are independent intents, both sticky until the task completes.
  class global_cancel_t {
  public:
    struct completion_t {
      bool retry_manual;
      bool terminate_app;
    };

    bool
    submit(bool require_no_video_session, bool terminate_app) {
      const unsigned flags = pending | (require_no_video_session ? 0u : manual) | (terminate_app ? terminate : 0u);
      return state.fetch_or(flags) == 0;
    }

    bool
    unconditional() const {
      return (state.load() & manual) != 0;
    }

    completion_t
    finish(bool skipped_auto_end) {
      const auto flags = state.exchange(0);
      return { skipped_auto_end && (flags & manual) != 0, (flags & terminate) != 0 };
    }

  private:
    static constexpr unsigned pending = 1;
    static constexpr unsigned manual = 2;
    static constexpr unsigned terminate = 4;
    std::atomic<unsigned> state { 0 };
  };
}  // namespace streaming
