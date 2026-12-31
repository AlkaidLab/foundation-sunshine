#include "src/video.h"
#include "src/video_bit_depth.h"
#include "../tests_common.h"

TEST(VideoBitDepth, CaptureCodecMustSupportNegotiatedFormat) {
  video::encoder_t::codec_t codec {};
  video::config_t config {};
  config.videoFormat = 2;
  EXPECT_FALSE(codec.supports(config));
  codec[video::encoder_t::PASSED] = true;
  EXPECT_TRUE(codec.supports(config));
  config.bitDepth = 10;
  EXPECT_FALSE(codec.supports(config));
  codec[video::encoder_t::DYNAMIC_RANGE] = true;
  EXPECT_TRUE(codec.supports(config));
  config.chromaSamplingType = 1;
  EXPECT_FALSE(codec.supports(config));
  codec[video::encoder_t::YUV444] = true;
  EXPECT_TRUE(codec.supports(config));
}

TEST(VideoBitDepth, IndependentSdrRequiresMain10And420) {
  using video::depth::select;
  int reservations = 0;
  auto supported = [&] { ++reservations; return true; };
  EXPECT_EQ(select("8", 1, 0, supported).bits, 8);
  EXPECT_STREQ(select("10", 0, 0, supported).fallback, "codec-unsupported");
  EXPECT_STREQ(select("10", 1, 1, supported).fallback, "pipeline-unsupported");
  EXPECT_EQ(reservations, 0);
  for (int codec : {1, 2}) {
    EXPECT_EQ(select("10", codec, 0, supported).bits, 10);
    EXPECT_STREQ(select("10", codec, 0, [] { return false; }).fallback, "encoder-unsupported");
  }
  EXPECT_EQ(reservations, 2);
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
