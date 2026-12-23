#include "src/video.h"
#include "src/video_bit_depth.h"
#include "../tests_common.h"

TEST(VideoBitDepth, IndependentSdrRequiresMain10And420) {
  using video::depth::select;
  EXPECT_EQ(select("10", 1, 3, 2, 0).bits, 10);
  EXPECT_EQ(select("10", 2, 2, 3, 0).bits, 10);
  EXPECT_EQ(select("8", 1, 3, 3, 0).bits, 8);
  EXPECT_STREQ(select("10", 0, 3, 3, 0).fallback, "codec-unsupported");
  EXPECT_STREQ(select("10", 1, 2, 3, 0).fallback, "encoder-unsupported");
  EXPECT_STREQ(select("10", 2, 3, 2, 0).fallback, "encoder-unsupported");
  EXPECT_STREQ(select("10", 1, 3, 3, 1).fallback, "pipeline-unsupported");
}

TEST(VideoBitDepth, SdrStaysRec709AcrossDesktopChanges) {
  video::config_t config {};
  config.encoderCscMode = 2;
  EXPECT_EQ(config.effective_bit_depth(), 8);
  config.bitDepth = 10;
  const auto policy = config.effective_frame_pipeline_policy();
  EXPECT_TRUE(policy.output.require_10bit);
  EXPECT_FALSE(policy.output.require_bt2020);
  EXPECT_EQ(policy.output.transfer, platf::wire_transfer_e::sdr);
  for (bool hdr : {false, true}) {
    auto color = video::colorspace_from_client_config(config, hdr);
    EXPECT_EQ(color.bit_depth, 10u);
    EXPECT_EQ(color.colorspace, video::colorspace_e::rec709);
    EXPECT_FALSE(video::colorspace_is_hdr(color));
  }
  config.bitDepth = 0;
  config.dynamicRange = 1;
  EXPECT_TRUE(video::colorspace_is_pq(video::colorspace_from_client_config(config, true)));
  EXPECT_EQ(video::colorspace_from_client_config(config, false).bit_depth, 10u);
  config.dynamicRange = 2;
  EXPECT_TRUE(video::colorspace_is_hlg(video::colorspace_from_client_config(config, true)));
}
