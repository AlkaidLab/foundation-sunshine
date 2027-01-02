/**
 * @file tests/unit/test_video_probe.cpp
 * @brief Tests for encoder probe policies.
 */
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
