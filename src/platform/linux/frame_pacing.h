/**
 * @file src/platform/linux/frame_pacing.h
 * @brief Group-based frame pacing shared by the Linux capture loops.
 *
 * The Windows backend anchors a pacing group to the first frame's presentation
 * timestamp and keeps the absolute phase (start + n*period) for the frames that
 * follow, invalidating the group when a slot is missed. The X11, Wayland, KMS
 * and NvFBC loops used to re-anchor to `now + period` on every miss, which folds
 * the snapshot latency into the cadence and makes it drift.
 */
#pragma once

#include <chrono>
#include <cstdint>
#include <optional>

namespace frame_pacing {
  struct group_t {
    std::optional<std::chrono::steady_clock::time_point> start;
    std::uint32_t frames = 0;

    void
    reset() {
      start.reset();
      frames = 0;
    }

    /**
     * @brief Absolute time the next frame of the group is due.
     *
     * Nullopt when no group is anchored or the slot has already been missed; a
     * missed slot also resets the group so the caller re-anchors on the frame it
     * captures next instead of compounding the lag.
     */
    std::optional<std::chrono::steady_clock::time_point>
    next_target(std::chrono::steady_clock::time_point now, std::chrono::nanoseconds period);

    /**
     * @brief Record a captured frame.
     * @param frame_timestamp Presentation timestamp of the frame; nullopt falls
     *        back to the capture completion time, like the Windows backend.
     */
    void
    observe(std::optional<std::chrono::steady_clock::time_point> frame_timestamp,
      std::chrono::steady_clock::time_point captured_at);
  };

  /** Group plus the configured period, so callers replace four lines with two. */
  class pacer_t {
  public:
    explicit pacer_t(std::chrono::nanoseconds period):
        period { period } {}

    /** @brief Target to sleep until, or nullopt when the caller must capture now. */
    std::optional<std::chrono::steady_clock::time_point>
    wait_target(std::chrono::steady_clock::time_point now) {
      return group.next_target(now, period);
    }

    /** @brief Record a captured frame and start or extend the pacing group. */
    void
    observe(std::optional<std::chrono::steady_clock::time_point> frame_timestamp,
      std::chrono::steady_clock::time_point captured_at = std::chrono::steady_clock::now()) {
      group.observe(frame_timestamp, captured_at);
    }

    /** @brief Drop the group after a timeout so the next frame re-anchors. */
    void
    reset() {
      group.reset();
    }

  private:
    group_t group;
    std::chrono::nanoseconds period;
  };
}  // namespace frame_pacing
