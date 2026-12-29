/**
 * @file tests/unit/test_video_probe.cpp
 * @brief Tests for encoder probe policies.
 */
#include <src/nvenc/reference_frames.h>
#include <src/video_probe.h>

#include <array>
#include <gtest/gtest.h>

TEST(VideoProbe, NativeAmfAdvertisesRfiOnlyWithLtrSlots) {
  EXPECT_FALSE(video::supports_ref_frame_invalidation("amdvce", true, 0));
  for (int slots = 1; slots <= 4; ++slots) {
    EXPECT_TRUE(video::supports_ref_frame_invalidation("amdvce", true, slots)) << slots;
  }
}

TEST(VideoProbe, AmdLtrSettingOnlyConstrainsNativeAmf) {
  for (int slots : { 0, 2 }) {
    EXPECT_TRUE(video::supports_ref_frame_invalidation("nvenc", true, slots));
    EXPECT_FALSE(video::supports_ref_frame_invalidation("software", false, slots));
    EXPECT_FALSE(video::supports_ref_frame_invalidation("amdvce", false, slots));
  }
}

TEST(VideoProbe, NvencHonorsDecoderAndHardwareLimitsIndependently) {
  using result = video::rfi_result_e;
  EXPECT_FALSE(video::supports_ref_frame_invalidation("nvenc", false, 4));
  for (int format : { 0, 1, 2 }) {
    const auto defaults = nvenc::negotiate_reference_frames(format, 0, true, true);
    EXPECT_EQ(defaults.dpb, format == 2 ? 8u : 5u);
    const auto single = nvenc::negotiate_reference_frames(format, 1, true, true);
    EXPECT_EQ(single.dpb, 1u);
    EXPECT_EQ(single.check_range(7, 7, 7), result::dpb_limit);
    const auto limited = nvenc::negotiate_reference_frames(format, 8, false, true);
    EXPECT_EQ(limited.dpb, 1u);
    EXPECT_EQ(limited.check_range(7, 7, 7), result::unsupported);
    const auto no_rfi = nvenc::negotiate_reference_frames(format, 4, true, false);
    EXPECT_EQ(no_rfi.dpb, 4u);
    EXPECT_EQ(no_rfi.check_range(7, 7, 7), result::unsupported);
  }
}

TEST(VideoProbe, NvencInvalidatesThroughLastOutputAndKeepsOneAnchor) {
  using result = video::rfi_result_e;
  const auto refs = nvenc::negotiate_reference_frames(1, 0, true, true);
  EXPECT_EQ(refs.check_range(7, 6, 10), result::invalid_range);
  EXPECT_EQ(refs.check_range(11, 11, 10), result::invalid_range);
  EXPECT_EQ(refs.check_range(7, 7, 10), result::recovery);
  EXPECT_EQ(refs.check_range(7, 7, 11), result::dpb_limit);
}

TEST(VideoProbe, NvencRfiWindowAtHighFrameRatesAndRoundTripTimes) {
  // Sweep 1,000 phases of detection and scheduling delay over [0, 2)
  // frames. Counts measure software eligibility only, before any driver call.
  const auto accepted = [](int fps, int rtt_ms, int client_limit) {
    const auto refs = nvenc::negotiate_reference_frames(1, client_limit, true, true);
    int count = 0;
    for (int phase = 0; phase < 1000; ++phase) {
      const auto elapsed = (fps * rtt_ms + phase * 2) / 1000;
      count += refs.check_range(100, 100, 100 + elapsed) == video::rfi_result_e::recovery;
    }
    return count;
  };
  EXPECT_EQ(accepted(60, 40, 0), 800);
  EXPECT_EQ(accepted(120, 40, 0), 0);
  EXPECT_EQ(accepted(120, 40, 8), 1000);
  EXPECT_EQ(accepted(240, 40, 8), 0);
  EXPECT_EQ(accepted(240, 40, 12), 700);
  EXPECT_EQ(accepted(240, 80, 12), 0);
  EXPECT_EQ(accepted(240, 5, 1), 0);
}

TEST(VideoProbe, PreservesCaptureReadyConfiguredDisplay) {
  const std::array displays { std::string { R"(\\.\DISPLAY7)" }, std::string { R"(\\.\DISPLAY9)" } };
  EXPECT_EQ(video::select_encoder_probe_display(R"(\\.\DISPLAY9)", displays), R"(\\.\DISPLAY9)");
}

TEST(VideoProbe, MissingConfiguredDisplayUsesBackendAutoselection) {
  const std::array displays { std::string { R"(\\.\DISPLAY7)" }, std::string { R"(\\.\DISPLAY9)" } };
  EXPECT_TRUE(video::select_encoder_probe_display(R"(\\.\DISPLAY18)", displays).empty());
}

TEST(VideoProbe, EmptyConfiguredDisplayPreservesBackendAutoselection) {
  const std::array displays { std::string { R"(\\.\DISPLAY7)" }, std::string { R"(\\.\DISPLAY9)" } };
  EXPECT_TRUE(video::select_encoder_probe_display({}, displays).empty());
}

TEST(VideoProbe, EmptyCaptureReadyListUsesBackendAutoselection) {
  const std::array<std::string, 0> displays {};
  EXPECT_TRUE(video::select_encoder_probe_display(R"(\\.\DISPLAY18)", displays).empty());
}
