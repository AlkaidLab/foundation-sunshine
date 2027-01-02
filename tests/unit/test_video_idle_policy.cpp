/**
 * @file tests/unit/test_video_idle_policy.cpp
 * @brief The variable-refresh-rate encode loop must never leave a client without video.
 */
#include <gtest/gtest.h>

#include "src/video_idle_policy.h"
#include "src/video_frame_event.h"

#include <thread>

using namespace std::chrono_literals;

namespace {
  bool
  skip(bool vrr, bool new_frame, bool idr, int min_fps, bool boost, std::uint64_t encoded, std::chrono::milliseconds idle) {
    return video::vrr_may_skip_encode(vrr, new_frame, idr, min_fps, boost, encoded, idle);
  }
}  // namespace

TEST(VideoIdlePolicy, OffWhenVariableRefreshRateIsOff) {
  EXPECT_FALSE(skip(false, false, false, 0, false, 10, 0ms));
}

TEST(VideoIdlePolicy, EncodesEveryNewFrame) {
  EXPECT_FALSE(skip(true, true, false, 0, false, 10, 0ms));
}

TEST(VideoIdlePolicy, SkipsWhileTheSourceIsStaticAndRecent) {
  EXPECT_TRUE(skip(true, false, false, 0, false, 10, 16ms));
  EXPECT_TRUE(skip(true, false, false, 0, false, 10, 499ms));
}

TEST(VideoIdlePolicy, RepeatsAfterTheKeepaliveWithoutAnyChange) {
  EXPECT_FALSE(skip(true, false, false, 0, false, 10, 500ms));
  EXPECT_FALSE(skip(true, false, false, 0, false, 10, 5s));
}

TEST(VideoIdlePolicy, TheFirstFrameOfASessionIsNeverSkipped) {
  // a static desktop at the start used to send nothing at all: black screen, then the client gave up
  EXPECT_FALSE(skip(true, false, false, 0, false, 0, 0ms));
  EXPECT_FALSE(skip(true, false, false, 0, false, 0, 10ms));
}

TEST(VideoIdlePolicy, AKeyFrameRequestIsAnswered) {
  EXPECT_FALSE(skip(true, false, true, 0, false, 10, 0ms));
}

TEST(VideoIdlePolicy, AMinimumRateOrAnInputBoostKeepsItsOwnCadence) {
  EXPECT_FALSE(skip(true, false, false, 30, false, 10, 0ms));
  EXPECT_FALSE(skip(true, false, false, 0, true, 10, 0ms));
}

TEST(VideoIdlePolicy, ExplicitMinimumCannotExceedStreamRate) {
  EXPECT_DOUBLE_EQ(video::minimum_frame_time_for_vrr(60, 320).count(), 1000.0 / 60);
  EXPECT_DOUBLE_EQ(video::minimum_frame_time_for_vrr(60, 30).count(), 1000.0 / 30);
  EXPECT_DOUBLE_EQ(video::minimum_frame_time_for_vrr(60, 0).count(), 2000.0 / 60);
}

TEST(VideoIdlePolicy, InputWakeRecomputesTheDeadlineWithoutSendingAnEarlyRepeat) {
  video::repeat_schedule_t repeats(50);
  const auto start = std::chrono::steady_clock::time_point {} + 1s;
  repeats.submitted(start, start + 1ms, start, false);
  const auto wake = start + 5ms;
  const auto original = repeats.deadline(wake, 100ms);
  EXPECT_TRUE(video::vrr_may_skip_encode(true, false, false, 10, true, 1, 4ms, wake < original));
  const auto boosted = repeats.deadline(wake, 20ms);
  EXPECT_EQ(boosted, start + 20ms);
  EXPECT_FALSE(video::vrr_may_skip_encode(true, false, false, 10, true, 1, 19ms, false));
  EXPECT_FALSE(video::vrr_may_skip_encode(true, true, false, 10, true, 1, 4ms, true));
  EXPECT_FALSE(video::vrr_may_skip_encode(true, false, true, 10, true, 1, 4ms, true));
  EXPECT_FALSE(video::vrr_may_skip_encode(true, false, false, 10, true, 0, 4ms, true));
  EXPECT_FALSE(video::vrr_may_skip_encode(true, false, false, 0, true, 1, 4ms, true));
}

TEST(VideoIdlePolicy, RepeatsKeepPhaseAndSkipMissedSlots) {
  video::repeat_schedule_t repeats(50);
  const auto start = std::chrono::steady_clock::time_point {} + 1s;
  const auto first = repeats.deadline(start, 20ms);
  EXPECT_EQ(first, start + 20ms);
  repeats.submitted(first + 1ms, first + 14ms, first, false);
  EXPECT_EQ(repeats.deadline(first + 14ms, 20ms), first + 20ms);
  repeats.submitted(first + 70ms, first + 71ms, first + 20ms, false);
  EXPECT_EQ(repeats.deadline(first + 71ms, 20ms), first + 90ms);
}

TEST(VideoIdlePolicy, EarlyCaptureAfterRepeatUsesNextStreamSlot) {
  video::repeat_schedule_t repeats(50);
  const auto start = std::chrono::steady_clock::time_point {} + 1s;
  repeats.submitted(start, start + 1ms, start, true);
  const auto due = repeats.deadline(start, 20ms);
  EXPECT_GT(due, start + 20ms);
  repeats.submitted(due, due + 1ms, due, false);
  repeats.submitted(due + 3ms, due + 4ms, due + 20ms, true);
  EXPECT_EQ(repeats.deadline(due + 4ms, 20ms), due + 40ms);
}

TEST(VideoIdlePolicy, BusyEncoderDefersOnlyTheFirstRepeatAfterMotion) {
  video::repeat_schedule_t repeats(50);
  const auto start = std::chrono::steady_clock::time_point {} + 1s;
  repeats.submitted(start, start + 13ms, start, true);
  const auto due = repeats.deadline(start + 13ms, 20ms);
  EXPECT_EQ(due, start + 60ms);
  EXPECT_EQ(repeats.deadline(start + 13ms, 100ms), start + 100ms);
  repeats.submitted(due, due + 13ms, due, false);
  EXPECT_EQ(repeats.deadline(due + 13ms, 20ms), due + 20ms);
}

TEST(VideoIdlePolicy, FastCaptureReplacesPriorBusyTimeout) {
  video::repeat_schedule_t repeats(50);
  const auto start = std::chrono::steady_clock::time_point {} + 1s;
  repeats.submitted(start, start + 13ms, start, true);
  const auto next = start + 25ms;
  repeats.submitted(next, next + 1ms, start + 60ms, true);
  EXPECT_LT(repeats.deadline(next + 1ms, 20ms), start + 60ms);
}

TEST(VideoFrameEvent, LatestFrameWinsEvenAtAnExpiredDeadline) {
  video::frame_event_t<int> frames(true);
  frames.raise(1);
  frames.raise(2);
  const auto now = std::chrono::steady_clock::now();
  EXPECT_EQ(frames.pop_until(now), 2);
  EXPECT_FALSE(frames.pop_until(now));
}

TEST(VideoFrameEvent, ReinitMarkerReleasesQueuedImageAndWakesBothWaitPaths) {
  using clock = std::chrono::steady_clock;
  struct frame_t {
    std::shared_ptr<int> image;
  };
  for (bool precise : { false, true }) {
    video::frame_event_t<frame_t> frames(precise);
    auto image = std::make_shared<int>(1);
    frames.raise(frame_t { image });
    frames.raise(frame_t {});
    EXPECT_EQ(image.use_count(), 1);
    ASSERT_TRUE(frames.pop(0ms));
    const auto deadline = clock::now() + 5s;
    std::jthread reinit([&] {
      std::this_thread::sleep_for(5ms);
      frames.raise(frame_t {});
    });
    auto marker = precise ? frames.pop_until(deadline) : frames.pop(5s);
    ASSERT_TRUE(marker);
    EXPECT_FALSE(marker->image);
    EXPECT_LT(clock::now(), deadline);
    frames.raise(frame_t { image });
    EXPECT_EQ(frames.pop(0ms)->image, image);
  }
}

TEST(VideoFrameEvent, CaptureAndStopWakeTheWaitingEncoder) {
  using clock = std::chrono::steady_clock;
  video::frame_event_t<int> frames(true);
  const auto deadline = clock::now() + 5s;
  std::jthread producer([&] {
    std::this_thread::sleep_for(5ms);
    frames.raise(1);
  });
  EXPECT_EQ(frames.pop_until(deadline), 1);
  producer.join();
  std::jthread stopper([&] {
    std::this_thread::sleep_for(5ms);
    frames.stop();
  });
  EXPECT_FALSE(frames.pop_until(deadline));
  EXPECT_FALSE(frames.running());
  EXPECT_LT(clock::now(), deadline);
}

TEST(VideoFrameEvent, SessionShutdownInterruptsBothWaitPathsWithoutStoppingOtherSessions) {
  for (bool precise : { false, true }) {
    std::stop_source session;
    video::frame_event_t<int> frames(precise), other(precise);
    auto wake = frames.stop_on(session.get_token());
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    std::jthread stopper([&] {
      std::this_thread::sleep_for(5ms);
      session.request_stop();
    });
    EXPECT_FALSE(precise ? frames.pop_until(deadline) : frames.pop(5s));
    EXPECT_FALSE(frames.running());
    EXPECT_LT(std::chrono::steady_clock::now(), deadline);
    EXPECT_TRUE(other.running());
  }
}

TEST(VideoFrameEvent, ShutdownBeforeCaptureCannotBeMissed) {
  std::stop_source session;
  session.request_stop();
  video::frame_event_t<int> frames(true);
  auto wake = frames.stop_on(session.get_token());
  EXPECT_FALSE(frames.running());
}
