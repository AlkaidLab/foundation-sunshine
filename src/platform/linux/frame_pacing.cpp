/**
 * @file src/platform/linux/frame_pacing.cpp
 * @brief Group-based frame pacing shared by the Linux capture loops.
 */
#include "frame_pacing.h"

namespace frame_pacing {
  std::optional<std::chrono::steady_clock::time_point>
  group_t::next_target(std::chrono::steady_clock::time_point now, std::chrono::nanoseconds period) {
    if (!start) {
      return std::nullopt;
    }

    const auto target = *start + period * static_cast<std::int64_t>(frames);
    if (target <= now) {
      // The slot is gone: forget the phase so the caller re-anchors on the frame
      // it captures next. Re-anchoring to `now` would bake the capture latency
      // into the cadence, which is what the Windows backend avoids.
      reset();
      return std::nullopt;
    }

    return target;
  }

  void
  group_t::observe(std::optional<std::chrono::steady_clock::time_point> frame_timestamp,
    std::chrono::steady_clock::time_point captured_at) {
    if (!start) {
      start = frame_timestamp.value_or(captured_at);
      frames = 1;
      return;
    }

    ++frames;
  }
}  // namespace frame_pacing
