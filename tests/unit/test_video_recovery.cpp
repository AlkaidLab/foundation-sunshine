/**
 * @file tests/unit/test_video_recovery.cpp
 * @brief Recovery wakeups, output attribution and native AMF LTR state.
 */
#include <gtest/gtest.h>

#include "src/amf/amf_ltr.h"
#include "src/video_frame_event.h"
#include "src/video_idle_policy.h"
#include "src/video_recovery.h"

#include <thread>

using namespace std::chrono_literals;

namespace {
  using video::idr_source_e;
  using video::recovery_clock;
  using video::rfi_result_e;
  using frames_t = video::frame_event_t<int>;

  TEST(VideoRecovery, ControlInterruptsBothWaitPathsWithoutACapture) {
    for (bool precise : { false, true }) {
      for (bool idr : { false, true }) {
        auto frames = std::make_shared<frames_t>(precise);
        video::recovery_requests_t requests;
        requests.attach(frames);
        std::jthread producer([&] {
          std::this_thread::sleep_for(5ms);
          if (idr) requests.request_idr(idr_source_e::client);
          else requests.invalidate(6, 7);
        });
        const auto deadline = recovery_clock::now() + 3s;
        EXPECT_FALSE(frames->pop_until(deadline, [&] { return requests.pending(); }));
        EXPECT_LT(recovery_clock::now(), deadline);
        EXPECT_TRUE(frames->running());
        EXPECT_FALSE(frames->peek());
        const auto batch = requests.take();
        EXPECT_EQ(batch.rfi, idr ? 0 : 1);
        EXPECT_EQ(batch.idr[static_cast<size_t>(idr_source_e::client)], idr ? 1 : 0);
      }
    }
  }

  TEST(VideoRecovery, PrepostedRequestAndLatestImageSurviveReattachment) {
    for (bool precise : { false, true }) {
      video::recovery_requests_t requests;
      requests.attach(std::make_shared<frames_t>(precise));
      requests.invalidate(6, 6);
      auto frames = std::make_shared<frames_t>(precise);
      requests.attach(frames);
      const auto deadline = recovery_clock::now() + 3s;
      auto pending = [&] { return requests.pending(); };
      EXPECT_FALSE(frames->pop_until(deadline, pending));
      EXPECT_LT(recovery_clock::now(), deadline);
      frames->raise(1);
      requests.invalidate(4, 7);
      frames->raise(2);
      EXPECT_EQ(frames->pop_until(deadline, pending), 2);
      const auto batch = requests.take();
      EXPECT_EQ(batch.first, 4);
      EXPECT_EQ(batch.last, 7);
      EXPECT_EQ(batch.rfi, 2);
      EXPECT_FALSE(requests.pending());
      EXPECT_FALSE(frames->peek());
    }
  }

  TEST(VideoRecovery, ConcurrentRequestsCoalesceWithoutCrossingSessions) {
    video::recovery_requests_t requests, other;
    auto frames = std::make_shared<frames_t>(true);
    requests.attach(frames);
    std::jthread idr([&] {
      for (int i = 0; i < 200; ++i) requests.request_idr(idr_source_e::client);
    });
    std::jthread rfi([&] {
      for (int i = 0; i < 200; ++i) requests.invalidate(i, i);
    });
    size_t received = 0;
    const auto deadline = recovery_clock::now() + 3s;
    while (received < 400 && recovery_clock::now() < deadline) {
      EXPECT_FALSE(frames->pop_until(deadline, [&] { return requests.pending(); }));
      const auto batch = requests.take();
      received += batch.rfi + batch.idr[static_cast<size_t>(idr_source_e::client)];
    }
    EXPECT_EQ(received, 400);
    EXPECT_FALSE(other.pending());
  }

  TEST(VideoRecovery, BothRfiOutcomesBypassStaticSkipAndCoveredRequestsDoNotSubmit) {
    for (auto result : { rfi_result_e::recovery, rfi_result_e::unsupported, rfi_result_e::dpb_limit,
                         rfi_result_e::no_anchor, rfi_result_e::ltr_disabled, rfi_result_e::driver_error }) {
      video::recovery_tracker_t tracker;
      const auto start = recovery_clock::now();
      tracker.submitted(8, start);
      const video::recovery_batch_t batch { start, {}, 1, 6, 6 };
      int calls = 0;
      auto invalidate = [&](auto, auto) {
        ++calls;
        return result;
      };
      ASSERT_TRUE(tracker.consume(batch, invalidate));
      const bool idr = result != rfi_result_e::recovery;
      EXPECT_EQ(tracker.needs_idr(), idr);
      for (int floor : { 0, 1 }) {
        EXPECT_FALSE(video::vrr_may_skip_encode(true, false, tracker.pending(), floor, false, 8, 1ms, true));
      }
      tracker.submitted(9, start + 2ms);
      EXPECT_FALSE(tracker.consume(batch, invalidate, start + 3ms));
      EXPECT_FALSE(tracker.pending());
      tracker.output(8, false, false, start + 3ms);
      EXPECT_EQ(tracker.stats.to_output.samples, 0);
      tracker.output(9, idr, !idr, start + 7ms);
      EXPECT_EQ(tracker.stats.to_submit.total, 2ms);
      EXPECT_EQ(tracker.stats.to_output.total, 7ms);
      EXPECT_EQ(tracker.stats.rfi_to_submit.total, 2ms);
      EXPECT_EQ(tracker.stats.rfi_to_output.total, 7ms);
      EXPECT_EQ(tracker.stats.idr_outputs, idr ? 1 : 0);
      EXPECT_EQ(tracker.stats.rfi_outputs, idr ? 0 : 1);
      EXPECT_FALSE(tracker.consume({ start + 8ms, {}, 1, 6, 8 }, invalidate));
      EXPECT_EQ(tracker.stats.covered, 2);
      EXPECT_EQ(calls, 1);
      EXPECT_TRUE(tracker.consume({ start + 9ms, {}, 1, 6, 9 }, invalidate));
      EXPECT_EQ(calls, 2);
    }
  }

  TEST(VideoRecovery, ExplicitIdrWinsWithoutCooldownOrPhantomOutput) {
    video::recovery_requests_t requests;
    video::recovery_tracker_t tracker;
    tracker.submitted(4, recovery_clock::now());
    requests.invalidate(2, 4);
    requests.request_idr(idr_source_e::display);
    requests.request_idr(idr_source_e::client);
    auto unexpected = [](auto, auto) {
      ADD_FAILURE() << "IDR takes precedence";
      return rfi_result_e::unsupported;
    };
    ASSERT_TRUE(tracker.consume(requests.take(), unexpected));
    EXPECT_TRUE(tracker.needs_idr());
    // A held HDR input or failed submission has no accepted PTS.
    tracker.output(4, false, false, recovery_clock::now());
    EXPECT_TRUE(tracker.needs_idr());
    EXPECT_EQ(tracker.stats.to_submit.samples, 0);
    tracker.submitted(6, recovery_clock::now());
    tracker.output(6, false, false, recovery_clock::now());
    EXPECT_EQ(tracker.stats.missed, 1);
    EXPECT_EQ(tracker.stats.to_output.samples, 0);
    requests.request_idr(idr_source_e::client);
    EXPECT_TRUE(tracker.consume(requests.take(), unexpected));
    tracker.submitted(7, recovery_clock::now());
    tracker.output(7, true, false, recovery_clock::now());
    EXPECT_EQ(tracker.stats.to_output.samples, 1);
    EXPECT_EQ(tracker.stats.requests[static_cast<size_t>(idr_source_e::client)], 2);
    EXPECT_EQ(tracker.stats.idr_outputs, 1);
    EXPECT_EQ(tracker.stats.rfi_to_output.samples, 1);
  }

  TEST(VideoRecovery, MissingOutputStopsSuppressingRetriesButStillMatchesLatePts) {
    for (bool progress : { false, true }) {
      video::recovery_tracker_t tracker;
      const auto start = recovery_clock::now();
      tracker.submitted(8, start);
      auto invalidate = [](auto, auto) { return rfi_result_e::recovery; };
      ASSERT_TRUE(tracker.consume({ start, {}, 1, 6, 6 }, invalidate));
      tracker.submitted(9, start + 1ms);
      const video::recovery_batch_t duplicate { start + 2ms, {}, 1, 6, 6 };
      EXPECT_FALSE(tracker.consume(duplicate, invalidate, start + 2ms));
      if (progress) {
        tracker.submitted(10, start + 3ms);
        tracker.output(10, false, false, start + 4ms);
      }
      const auto retry = start + (progress ? 5ms : 51ms);
      // The mailbox timestamp is unchanged even if consumption was delayed.
      EXPECT_TRUE(tracker.consume(duplicate, invalidate, retry));
      tracker.submitted(11, retry);
      EXPECT_EQ(tracker.stats.rfi_to_submit.total, 1ms + (retry - duplicate.requested));
      tracker.output(11, false, true, retry + 1ms);
      tracker.output(9, false, false, retry + 2ms);
      EXPECT_EQ(tracker.stats.missed, 1);
      EXPECT_FALSE(tracker.pending());
      EXPECT_FALSE(tracker.consume({ retry + 3ms, {}, 1, 6, 6 }, invalidate));
    }
  }

  TEST(VideoRecovery, QueuedRfiPredatesRejectedHdrIdr) {
    video::recovery_tracker_t tracker;
    const auto t = recovery_clock::now();
    tracker.request_idr(idr_source_e::hdr, t + 10ms);
    tracker.rejected(t + 11ms);
    ASSERT_TRUE(tracker.consume({ t, {}, 1, 6, 6 }, [](auto, auto) { return rfi_result_e::unsupported; }));
    tracker.submitted(9, t + 20ms);
    tracker.output(9, true, false, t + 30ms);
    EXPECT_EQ(tracker.stats.to_submit.total, 20ms);
    EXPECT_EQ(tracker.stats.to_output.total, 30ms);
    EXPECT_EQ(tracker.stats.rfi_to_submit.total, 20ms);
    EXPECT_EQ(tracker.stats.rfi_to_output.total, 30ms);
  }

  TEST(VideoRecovery, BitrateSuccessorPreservesClientRetryWithoutRenewingBudget) {
    for (bool client : { false, true }) {
      video::recovery_tracker_t tracker;
      const auto t = recovery_clock::now();
      tracker.request_idr(client ? idr_source_e::client : idr_source_e::bitrate, t);
      tracker.submitted(9, t + 1ms);
      tracker.request_idr(idr_source_e::bitrate, t + 2ms);
      tracker.submitted(10, t + 3ms);
      tracker.output(9, false, false, t + 4ms);
      EXPECT_FALSE(tracker.pending());
      tracker.output(10, false, false, t + 5ms);
      ASSERT_EQ(tracker.needs_idr(), client);
      EXPECT_EQ(tracker.retry_due(), client);
      if (!client) continue;
      tracker.submitted(11, t + 6ms);
      tracker.request_idr(idr_source_e::bitrate, t + 7ms);
      tracker.submitted(12, t + 8ms);
      tracker.output(11, false, false, t + 9ms);
      tracker.output(12, false, false, t + 10ms);
      EXPECT_FALSE(tracker.pending());
      EXPECT_FALSE(tracker.retry_due());
    }
  }

  TEST(VideoRecovery, MultipleFailuresExtendOneSuccessorSample) {
    video::recovery_tracker_t tracker;
    const auto t = recovery_clock::now();
    tracker.submitted(8, t);
    auto invalidate = [](auto, auto) { return rfi_result_e::recovery; };
    ASSERT_TRUE(tracker.consume({ t, {}, 1, 6, 6 }, invalidate));
    tracker.submitted(9, t + 1ms);
    ASSERT_TRUE(tracker.consume({ t + 2ms, {}, 1, 5, 8 }, invalidate));
    tracker.submitted(10, t + 3ms);
    tracker.request_idr(idr_source_e::client, t + 4ms);
    tracker.submitted(11, t + 5ms);
    tracker.output(10, false, false, t + 6ms);
    tracker.output(9, false, false, t + 7ms);
    tracker.output(11, true, false, t + 8ms);
    for (auto stats : { tracker.stats.to_submit, tracker.stats.rfi_to_submit }) {
      EXPECT_EQ(stats.samples, 3);
      EXPECT_EQ(stats.total, 7ms);
      EXPECT_EQ(stats.peak, 5ms);
    }
    EXPECT_EQ(tracker.stats.to_output.total, 8ms);
    EXPECT_EQ(tracker.stats.rfi_to_output.total, 8ms);
  }

  TEST(VideoRecovery, FailedRfiAndMissedSuccessorIdrRetryOnce) {
    for (bool success : { false, true }) {
      video::recovery_tracker_t tracker;
      const auto start = recovery_clock::now();
      tracker.submitted(8, start);
      ASSERT_TRUE(tracker.consume({ start, {}, 1, 6, 6 }, [](auto, auto) { return rfi_result_e::recovery; }));
      tracker.submitted(9, start + 1ms);
      tracker.request_idr(idr_source_e::client, start + 2ms);
      tracker.submitted(10, start + 3ms);
      tracker.output(9, false, false, start + 4ms);
      EXPECT_FALSE(tracker.pending());
      tracker.output(10, false, false, start + 5ms);
      ASSERT_TRUE(tracker.needs_idr());
      EXPECT_TRUE(tracker.retry_due());
      tracker.attempting();
      tracker.submitted(11, start + 6ms);
      tracker.output(11, success, false, start + 7ms);
      EXPECT_FALSE(tracker.pending());
      EXPECT_FALSE(tracker.retry_due());
      EXPECT_EQ(tracker.stats.missed, success ? 2 : 3);
      EXPECT_EQ(tracker.stats.rfi_to_output.total, success ? 7ms : 0ms);
      tracker.request_idr(idr_source_e::client, start + 8ms);
      EXPECT_TRUE(tracker.needs_idr());
    }
  }

  TEST(VideoRecovery, RejectedRecoveryInterruptsIdleWaitAndBacksOffOnRepeatedFailure) {
    for (bool precise : { false, true }) {
      frames_t frames(precise);
      video::recovery_tracker_t tracker;
      auto start = recovery_clock::now();
      tracker.rejected(start);
      EXPECT_FALSE(tracker.retry_due());
      tracker.submitted(8, start);
      ASSERT_TRUE(tracker.consume({ start, {}, 1, 6, 6 }, [](auto, auto) { return rfi_result_e::recovery; }));
      tracker.attempting();
      tracker.rejected(start);
      const auto deadline = start + 1s;
      ASSERT_TRUE(tracker.retry_due());
      EXPECT_FALSE(frames.pop_until(tracker.wait_deadline(deadline), [&] { return tracker.retry_due(); }));
      EXPECT_LT(recovery_clock::now(), deadline);
      tracker.attempting();
      const auto rejected = recovery_clock::now();
      tracker.rejected(rejected);
      EXPECT_EQ(tracker.wait_deadline(deadline), rejected + 10ms);
      const auto period = std::chrono::duration_cast<recovery_clock::duration>(video::minimum_frame_time_for_vrr(240, 0));
      ASSERT_LT(period, 10ms);
      EXPECT_EQ(tracker.wait_deadline(rejected + period), rejected + 10ms);
      frames.raise(10);
      EXPECT_EQ(frames.pop_until(tracker.wait_deadline(rejected + period), [&] { return tracker.retry_due(); }), 10);
      EXPECT_FALSE(frames.pop_until(tracker.wait_deadline(deadline), [&] { return tracker.retry_due(); }));
      EXPECT_TRUE(tracker.retry_due());
      EXPECT_EQ(tracker.stats.to_submit.samples, 0);
      tracker.attempting();
      tracker.submitted(11, recovery_clock::now());
      EXPECT_TRUE(tracker.awaiting_rfi(11));
      EXPECT_EQ(tracker.wait_deadline(deadline), deadline);
      EXPECT_FALSE(tracker.retry_due());
    }
  }

  TEST(VideoRecovery, MissingReferenceConfirmationFallsBackWithoutCountingAPFrame) {
    video::recovery_tracker_t tracker;
    const auto start = recovery_clock::now();
    tracker.submitted(8, start);
    ASSERT_TRUE(tracker.consume({ start, {}, 1, 6, 8 }, [](auto, auto) { return rfi_result_e::recovery; }));
    tracker.submitted(9, start + 1ms);
    tracker.output(9, false, false, start + 3ms);
    EXPECT_TRUE(tracker.needs_idr());
    EXPECT_EQ(tracker.stats.rfi_outputs, 0);
    EXPECT_TRUE(tracker.retry_due());
    tracker.attempting();
    EXPECT_FALSE(tracker.retry_due());
    EXPECT_TRUE(tracker.needs_idr());
    EXPECT_EQ(tracker.stats.fallbacks[static_cast<size_t>(rfi_result_e::driver_error)], 1);
    tracker.submitted(10, start + 5ms);
    tracker.output(10, true, false, start + 6ms);
    EXPECT_EQ(tracker.stats.to_output.total, 6ms);
  }

  void
  submit(amf::ltr_state_t &ltr, unsigned frame, bool idr = false) {
    const auto slot = ltr.mark(frame, idr);
    ltr.submitted(frame, idr, slot);
    ltr.output(frame, idr, slot);
  }

  TEST(AmfLtr, ForcedIdrClearsPendingRecoveryAndPreviousAnchors) {
    for (int count = 1; count <= 4; ++count) {
      amf::ltr_state_t ltr(count);
      for (unsigned frame = 1; frame <= 9; ++frame) submit(ltr, frame, frame == 1);
      ASSERT_EQ(ltr.invalidate(9, 9), rfi_result_e::recovery);
      ASSERT_GE(ltr.pending_reference(), 0);
      submit(ltr, 10, true);
      EXPECT_EQ(ltr.pending_reference(), -1);
      submit(ltr, 11);
      ASSERT_EQ(ltr.invalidate(11, 11), rfi_result_e::recovery);
      EXPECT_EQ(ltr.pending_reference(), 0);
      EXPECT_EQ(ltr.invalidate(10, 11), rfi_result_e::no_anchor);
    }
  }

  TEST(AmfLtr, LossInvalidatesThroughLatestAcceptedInputIncludingDelayedMarks) {
    for (bool delayed : { false, true }) {
      amf::ltr_state_t ltr(3);
      for (unsigned frame = 1; frame <= 7; ++frame) submit(ltr, frame, frame == 1);
      ASSERT_EQ(ltr.mark(8, false), 2);
      ltr.submitted(8, false, 2);
      if (!delayed) ltr.output(8, false, 2);
      ASSERT_EQ(ltr.invalidate(6, 6), rfi_result_e::recovery);
      EXPECT_EQ(ltr.pending_reference(), 1);
      if (delayed) ltr.output(8, false, 2);
      submit(ltr, 9);
      submit(ltr, 10);
      ASSERT_EQ(ltr.invalidate(10, 10), rfi_result_e::recovery);
      EXPECT_EQ(ltr.pending_reference(), 1);  // Frame 4, never frame 8.
    }
  }

  TEST(AmfLtr, RejectedInputDoesNotConsumeReferenceOrAdvanceRotation) {
    amf::ltr_state_t ltr(3);
    submit(ltr, 1, true);
    EXPECT_EQ(ltr.mark(4, false), 1);
    EXPECT_EQ(ltr.mark(8, false), 1);
    EXPECT_EQ(ltr.invalidate(6, 6), rfi_result_e::invalid_range);
    submit(ltr, 8);
    ASSERT_EQ(ltr.invalidate(8, 8), rfi_result_e::recovery);
    EXPECT_EQ(ltr.mark(9, true), 0);
    EXPECT_EQ(ltr.pending_reference(), 0);
    EXPECT_EQ(ltr.mark(12, false), -1);
    submit(ltr, 12);
    EXPECT_EQ(ltr.pending_reference(), -1);
  }

  TEST(AmfLtr, OnlyConfirmedSlotInCurrentGenerationMayBeReferenced) {
    amf::ltr_state_t ltr(3);
    submit(ltr, 1, true);
    ltr.submitted(4, false, 1);
    ltr.submitted(5, true, 0);
    ltr.output(4, false, 1);
    ltr.output(1, true, 0);
    ltr.submitted(6, false, -1);
    EXPECT_EQ(ltr.invalidate(6, 6), rfi_result_e::no_anchor);
    ltr.output(5, true, 0);
    EXPECT_EQ(ltr.invalidate(6, 6), rfi_result_e::recovery);
    EXPECT_EQ(ltr.pending_reference(), 0);
    submit(ltr, 7);
    ltr.submitted(8, false, 1);
    ltr.output(8, false, -1);
    submit(ltr, 9);
    EXPECT_EQ(ltr.invalidate(9, 9), rfi_result_e::recovery);
    EXPECT_EQ(ltr.pending_reference(), 0);
  }

  TEST(AmfLtr, AutonomousIdrClearsOlderMarksButPreservesLaterSubmissions) {
    amf::ltr_state_t ltr(3);
    submit(ltr, 1, true);
    submit(ltr, 4);
    ltr.submitted(6, false, -1);
    ltr.submitted(8, false, 2);
    ltr.output(6, true, -1);
    ltr.output(4, false, 1);
    ltr.output(8, false, 2);
    submit(ltr, 9);
    ASSERT_EQ(ltr.invalidate(9, 9), rfi_result_e::recovery);
    EXPECT_EQ(ltr.pending_reference(), 2);
    EXPECT_EQ(ltr.invalidate(7, 7), rfi_result_e::no_anchor);
  }

  TEST(AmfLtr, AutonomousIdrNeedsAnActualMarkAndCannotReviveDiscardedFrames) {
    for (bool discarded : { false, true }) {
      amf::ltr_state_t ltr(3);
      submit(ltr, 1, true);
      ltr.submitted(6, false, -1);
      if (discarded) ASSERT_EQ(ltr.invalidate(6, 6), rfi_result_e::recovery);
      ltr.output(6, true, 0);
      EXPECT_EQ(ltr.pending_reference(), -1);
      submit(ltr, 7);
      EXPECT_EQ(ltr.invalidate(7, 7), discarded ? rfi_result_e::no_anchor : rfi_result_e::recovery);
    }
  }

  TEST(AmfLtr, RequestedButMissingIdrDoesNotEstablishBaseline) {
    amf::ltr_state_t ltr(3);
    submit(ltr, 1, true);
    ltr.submitted(5, true, 0);
    ltr.output(5, false, 0);
    submit(ltr, 6);
    EXPECT_EQ(ltr.invalidate(6, 6), rfi_result_e::no_anchor);
  }

  TEST(VideoRecovery, LateFailedRfiCannotScheduleAnotherIdrBehindAnAcceptedOne) {
    video::recovery_tracker_t tracker;
    const auto start = recovery_clock::now();
    tracker.submitted(8, start);
    ASSERT_TRUE(tracker.consume({ start, {}, 1, 6, 8 }, [](auto, auto) { return rfi_result_e::recovery; }));
    tracker.submitted(9, start + 1ms);
    tracker.request_idr(idr_source_e::client, start + 2ms);
    tracker.submitted(10, start + 3ms);
    tracker.output(9, false, false, start + 4ms);
    EXPECT_FALSE(tracker.pending());
    EXPECT_FALSE(tracker.retry_due());
    for (auto stats : { tracker.stats.to_submit, tracker.stats.rfi_to_submit }) {
      EXPECT_EQ(stats.samples, 2);
      EXPECT_EQ(stats.total, 4ms);
      EXPECT_EQ(stats.peak, 3ms);
    }
    tracker.output(10, true, false, start + 5ms);
    EXPECT_EQ(tracker.stats.idr_outputs, 1);
    EXPECT_EQ(tracker.stats.to_output.samples, 1);
  }

  TEST(VideoRecovery, RebuildDiscardsOldTicketsAndKeepsSessionCounts) {
    video::recovery_tracker_t tracker;
    const auto start = recovery_clock::now();
    tracker.request_idr(idr_source_e::client, start);
    tracker.submitted(5, start);
    tracker.rebuilt();
    EXPECT_EQ(tracker.stats.missed, 1);
    EXPECT_EQ(tracker.stats.requests[static_cast<size_t>(idr_source_e::client)], 1);
    EXPECT_EQ(tracker.stats.requests[static_cast<size_t>(idr_source_e::rebuild)], 1);
    EXPECT_TRUE(tracker.needs_idr());
    tracker.submitted(6, recovery_clock::now());
    tracker.output(6, true, false, recovery_clock::now());
    EXPECT_EQ(tracker.stats.to_output.samples, 1);
    EXPECT_EQ(tracker.stats.unrequested_idr, 0);
  }

  TEST(AmfLtr, DisabledByDefault) {
    amf::ltr_state_t ltr;
    EXPECT_EQ(ltr.mark(1, true), -1);
    EXPECT_EQ(ltr.mark(4, false), -1);
    EXPECT_EQ(ltr.invalidate(2, 3), rfi_result_e::ltr_disabled);
  }
}  // namespace
