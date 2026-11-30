/**
 * @file tests/unit/test_frame_pacing.cpp
 * @brief Phase anchoring for the Linux capture loops' pacing groups.
 */
#include <chrono>
#include <optional>

#include <gtest/gtest.h>

#include "src/platform/linux/frame_pacing.h"

using namespace std::chrono_literals;
using frame_pacing::group_t;

namespace {
  using clock = std::chrono::steady_clock;
  const auto origin = clock::time_point { 1000s };
}

TEST(FramePacing, NoGroupAsksForImmediateCapture) {
  group_t group;
  EXPECT_FALSE(group.next_target(origin, 16666667ns));
}

TEST(FramePacing, FirstFrameAnchorsTheGroupToItsTimestamp) {
  group_t group;
  const auto timestamp = origin + 7ms;
  group.observe(timestamp, origin + 20ms);
  EXPECT_EQ(group.frames, 1u);
  EXPECT_EQ(group.next_target(origin + 20ms, 16ms), timestamp + 16ms);
}

TEST(FramePacing, GroupKeepsAbsolutePhase) {
  group_t group;
  const auto start = origin;
  group.observe(start, start);
  for (int i = 0; i < 3; ++i) {
    const auto now = start + 16ms * i + 1ms;
    const auto target = group.next_target(now, 16ms);
    ASSERT_TRUE(target.has_value());
    EXPECT_EQ(*target, start + 16ms * (i + 1));
    group.observe(*target, *target);
  }
  EXPECT_EQ(group.frames, 4u);
}

TEST(FramePacing, MissingASlotDropsTheGroup) {
  group_t group;
  group.observe(origin, origin);
  // The next slot (origin + 16ms) is already in the past.
  EXPECT_FALSE(group.next_target(origin + 17ms, 16ms));
  EXPECT_EQ(group.frames, 0u);
  // A frame captured after the miss starts a fresh group.
  group.observe(origin + 25ms, origin + 25ms);
  EXPECT_EQ(group.next_target(origin + 26ms, 16ms), origin + 41ms);
}

TEST(FramePacing, FramesWithoutATimestampUseTheCaptureTime) {
  group_t group;
  group.observe(std::nullopt, origin);
  EXPECT_EQ(group.next_target(origin, 16ms), origin + 16ms);
}

TEST(FramePacing, PacerResetsAfterATimeout) {
  frame_pacing::pacer_t pacer { 16ms };
  pacer.observe(origin, origin);
  ASSERT_TRUE(pacer.wait_target(origin + 1ms).has_value());
  pacer.reset();
  EXPECT_FALSE(pacer.wait_target(origin + 1ms).has_value());
}
