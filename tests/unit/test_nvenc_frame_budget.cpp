/**
 * @file tests/unit/test_nvenc_frame_budget.cpp
 * @brief Native NVENC session policy tests without a GPU or SDK.
 */
#include "src/nvenc/frame_budget.h"

#include <gtest/gtest.h>

namespace {
  using split = nvenc::nvenc_split_frame_encoding;
  using pass = nvenc::nvenc_two_pass;

  TEST(NvencFrameBudget, AutoSplitRequiresCodecHeightAndUllPreset) {
    for (int codec : { 1, 2 }) {
      const int height = codec == 1 ? 2112 : 2048;
      const nvenc::split_frame_params params { codec, split::driver_decides, false };
      EXPECT_EQ(nvenc::evaluate_frame_budget(4, 3840, height - 2, 120, 2, false, params).num_engines, 1);
      EXPECT_EQ(nvenc::evaluate_frame_budget(4, 3840, height, 120, 2, false, params).num_engines, 2);
      EXPECT_EQ(nvenc::evaluate_frame_budget(5, 3840, height, 120, 2, false, params).num_engines, 1);
    }
  }

  TEST(NvencFrameBudget, RechecksImplicitSplitWhenClamping) {
    const nvenc::split_frame_params params { 1, split::driver_decides, false };
    const auto guarded = nvenc::evaluate_frame_budget(5, 3840, 2160, 120, 2, true, params);
    const auto original = nvenc::evaluate_frame_budget(5, 3840, 2160, 120, 2, false, params);
    EXPECT_TRUE(guarded.clamped);
    EXPECT_EQ(guarded.effective_preset, 4);
    EXPECT_EQ(guarded.num_engines, 2);
    EXPECT_LE(guarded.estimated_ms, guarded.budget_ms);
    EXPECT_DOUBLE_EQ(guarded.configured_estimated_ms, original.estimated_ms);
    EXPECT_EQ(original.effective_preset, 5);
    EXPECT_EQ(original.num_engines, 1);
    EXPECT_FALSE(original.clamped);
  }

  TEST(NvencFrameBudget, ForcedSplitRespectsEngineCountAndIncompatibleModes) {
    const auto engines = [](int codec, split mode, int count, bool weighted = false) {
      return nvenc::evaluate_frame_budget(6, 2560, 1440, 120, count, false, { codec, mode, weighted }).num_engines;
    };
    EXPECT_EQ(engines(0, split::force_enabled, 2), 1);
    EXPECT_EQ(engines(1, split::two_strips, 2, true), 1);
    EXPECT_EQ(engines(1, split::disabled, 2), 1);
    EXPECT_EQ(engines(1, split::two_strips, 4), 2);
    EXPECT_EQ(engines(2, split::three_strips, 4), 3);
    EXPECT_EQ(engines(2, split::four_strips, 2), 2);
    EXPECT_EQ(engines(2, split::force_enabled, 1), 1);
    EXPECT_EQ(engines(2, split::force_enabled, 2), 2);
  }

  TEST(NvencFrameBudget, AutoPassUsesNegotiatedRateAndCodec) {
    nvenc::nvenc_config config;
    config.two_pass = pass::automatic;
    for (int codec : { 1, 2 }) {
      for (double fps : { 119.88, 120000.0 / 1001, 120.0, 240.0 }) {
        EXPECT_EQ(nvenc::resolve_two_pass(config, codec, fps), pass::disabled);
      }
      for (double fps : { 0.0, 60.0, 119.0 }) {
        EXPECT_EQ(nvenc::resolve_two_pass(config, codec, fps), pass::quarter_resolution);
      }
    }
    EXPECT_EQ(nvenc::resolve_two_pass(config, 0, 144), pass::quarter_resolution);
  }

  TEST(NvencFrameBudget, VbrAutoPassSupportsAutomaticAndExplicitTargetQuality) {
    nvenc::nvenc_config config;
    config.two_pass = pass::automatic;
    config.rate_control_mode = nvenc::nvenc_rate_control_mode::vbr;
    for (int quality : { 0, 24 }) {
      config.target_quality = quality;
      for (int codec : { 1, 2 }) {
        EXPECT_EQ(nvenc::resolve_two_pass(config, codec, 120000.0 / 1001), pass::disabled);
        EXPECT_EQ(nvenc::resolve_two_pass(config, codec, 144), pass::disabled);
        EXPECT_EQ(nvenc::resolve_two_pass(config, codec, 60), pass::quarter_resolution);
      }
      EXPECT_EQ(nvenc::resolve_two_pass(config, 0, 144), pass::quarter_resolution);
    }
  }

  TEST(NvencFrameBudget, ExplicitPassModesOverrideAutoPolicy) {
    nvenc::nvenc_config config;
    for (auto rc : { nvenc::nvenc_rate_control_mode::cbr, nvenc::nvenc_rate_control_mode::vbr }) {
      config.rate_control_mode = rc;
      for (auto mode : { pass::disabled, pass::quarter_resolution, pass::full_resolution }) {
        config.two_pass = mode;
        EXPECT_EQ(nvenc::resolve_two_pass(config, 1, 60), mode);
        EXPECT_EQ(nvenc::resolve_two_pass(config, 2, 240), mode);
      }
    }
  }
}  // namespace
