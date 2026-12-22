/**
 * @file src/video_idle_policy.h
 * @brief When the variable-refresh-rate encode loop may stay silent.
 *
 * Header only and free of host dependencies, so the rule has its own unit test.
 */
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>

namespace video {
  inline std::chrono::duration<double, std::milli>
  minimum_frame_time_for_vrr(int stream_fps, int minimum_fps_target) {
    const int fps = std::max(stream_fps, 1);
    return std::chrono::duration<double, std::milli> {
      minimum_fps_target > 0 ? 1000.0 / std::min(fps, minimum_fps_target) : 2000.0 / fps
    };
  }

  class repeat_schedule_t {
    using clock = std::chrono::steady_clock;
    const clock::duration stream_period;
    clock::time_point last_slot {};
    clock::time_point quiet_until {};

  public:
    explicit repeat_schedule_t(int stream_fps):
        stream_period { std::chrono::duration_cast<clock::duration>(std::chrono::seconds(1)) / std::max(stream_fps, 1) } {}

    clock::time_point
    deadline(clock::time_point now, clock::duration period) const {
      if (last_slot == clock::time_point {}) return now + period;
      return std::max(last_slot + period, quiet_until);
    }

    void
    submitted(clock::time_point start, clock::time_point end, clock::time_point due, bool fresh) {
      if (fresh) {
        // Count a capture immediately following a repeat against the stream limit.
        last_slot = std::clamp(last_slot + stream_period, start, start + stream_period);
        // Allow capture jitter. When encoding already occupies most of a frame,
        // only start repeating after a short pause in motion.
        const bool busy = end - start > stream_period / 2;
        quiet_until = start + (busy ? 3 * stream_period : stream_period + stream_period / 3);
      }
      else {
        last_slot = start >= due && start < due + stream_period ? due : start;
        quiet_until = {};
      }
    }
  };

  /**
   * A stream that has had nothing to show for this long gets one repeated frame. A static desktop (a launcher splash
   * that does not move, a desktop nobody touches) publishes no new frame, and a client that receives no video packet
   * at all treats the connection as dead after a few seconds: black screen, then a disconnect.
   */
  inline constexpr std::chrono::milliseconds vrr_idle_keepalive { 500 };

  /**
   * @brief Whether the encode loop may skip this round (variable refresh rate, no new frame).
   *
   * Skipping is what variable refresh rate asks for: encode only when the source changed. It is never allowed for
   * the very first frame of a session, nor when the client asked for a key frame, nor when a minimum rate or an input
   * boost keeps the cadence, nor when the stream has been silent for vrr_idle_keepalive.
   *
   * @param variable_refresh_rate The host setting.
   * @param has_new_frame A captured frame is ready for this round.
   * @param requested_idr_frame The client asked for a key frame.
   * @param minimum_fps_target The host minimum rate (0 = none).
   * @param input_boost_active The input activity boost holds the cadence.
   * @param frames_encoded How many frames this session has encoded so far.
   * @param since_last_encode Time since the last encoded frame.
   * @param before_repeat_deadline The wait ended early, for example on input activity.
   */
  [[nodiscard]] constexpr bool
  vrr_may_skip_encode(
    bool variable_refresh_rate,
    bool has_new_frame,
    bool requested_idr_frame,
    int minimum_fps_target,
    bool input_boost_active,
    std::uint64_t frames_encoded,
    std::chrono::steady_clock::duration since_last_encode,
    bool before_repeat_deadline = false) {
    if (!variable_refresh_rate || has_new_frame || requested_idr_frame || frames_encoded == 0) {
      return false;
    }
    if (minimum_fps_target > 0) {
      // Recompute the deadline at boost speed before sending a repeat.
      return before_repeat_deadline;
    }
    return !input_boost_active && since_last_encode < vrr_idle_keepalive;
  }
}  // namespace video
