#include <limits>

#include <gtest/gtest.h>

#include "src/hdr/hlg_capture_peak.h"

TEST(HlgCapturePeak, PreservesUsableCaptureValues) {
  const hdr::client_display_capabilities_t client { true, 1200.0f };
  for (const auto peak : { 100, 678, 1000, 10000 }) {
    EXPECT_FLOAT_EQ(hdr::resolve_hlg_peak(peak, client), peak);
  }
}

TEST(HlgCapturePeak, RejectsTransientReadingsAndInvalidTargets) {
  hdr::client_display_capabilities_t client { true, 1200.0f };
  for (const auto peak : { 0, 80, 99, 10001, 65535 }) {
    EXPECT_FLOAT_EQ(hdr::resolve_hlg_peak(peak, client), 1200.0f);
  }
  client.reported = false;
  EXPECT_FLOAT_EQ(hdr::resolve_hlg_peak(80, client), 1000.0f);
  client.reported = true;
  for (const auto peak : { 80.0f, 10001.0f, std::numeric_limits<float>::quiet_NaN() }) {
    client.max_nits = peak;
    EXPECT_FLOAT_EQ(hdr::resolve_hlg_peak(80, client), 1000.0f);
  }
}

TEST(HlgCapturePeak, DetectsRecoveryBeforeFirstPoll) {
  hdr::hlg_capture_baseline_t baseline;
  for (const auto initial : { 0, 80, 600 }) {
    const auto sample = baseline.record(initial);
    EXPECT_TRUE(baseline.changed(1200));
    EXPECT_FALSE(baseline.changed(1200));
  }
}

TEST(HlgCapturePeak, StableAndUnavailableReadingsDoNotLoop) {
  hdr::hlg_capture_baseline_t baseline;
  EXPECT_FALSE(baseline.changed(1200));
  auto sample = baseline.record(1200);
  EXPECT_FALSE(baseline.changed(1200));
  sample = baseline.record(80);
  EXPECT_FALSE(baseline.changed(80));
  sample = baseline.record(0);
  EXPECT_FALSE(baseline.changed(80));
  sample = baseline.record(80);
  baseline.reset();
  EXPECT_FALSE(baseline.changed(1000));
}

TEST(HlgCapturePeak, SharedEncodersWithDifferentReadingsRequireReinit) {
  hdr::hlg_capture_baseline_t baseline;
  auto first = baseline.record(1200);
  auto second = baseline.record(80);
  EXPECT_TRUE(baseline.changed(1200));
  first = baseline.record(1200);
  second = baseline.record(1200);
  EXPECT_FALSE(baseline.changed(1200));
}

TEST(HlgCapturePeak, FailedEncoderDoesNotRestartSurvivingSession) {
  hdr::hlg_capture_baseline_t baseline;
  const auto active = baseline.record(1200);
  auto failed = baseline.record(80);
  failed.reset();
  EXPECT_FALSE(baseline.changed(1200));
  auto surviving = baseline.record(80);
  auto failedAgain = baseline.record(1200);
  failedAgain.reset();
  EXPECT_TRUE(baseline.changed(1200));
}
