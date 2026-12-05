/**
 * @file tests/unit/test_hdr_eotf.cpp
 */
#include <gtest/gtest.h>

#include "src/platform/linux/drm_hdr_probe.h"

TEST(HdrEotf, SdrIsNotHdr) {
  EXPECT_EQ(drm_hdr::eotf_of(0), drm_hdr::eotf_t::sdr);
  EXPECT_FALSE(drm_hdr::eotf_is_hdr(drm_hdr::eotf_of(0)));
}

TEST(HdrEotf, PqIsHdr) {
  EXPECT_EQ(drm_hdr::eotf_of(2), drm_hdr::eotf_t::pq);
  EXPECT_TRUE(drm_hdr::eotf_is_hdr(drm_hdr::eotf_of(2)));
}

TEST(HdrEotf, UnsupportedTransfersStillCountAsHdr) {
  // The metadata says the signal is not SDR; the encoders may not understand
  // traditional gamma or HLG, but claiming SDR would hide the mismatch.
  EXPECT_TRUE(drm_hdr::eotf_is_hdr(drm_hdr::eotf_of(1)));
  EXPECT_TRUE(drm_hdr::eotf_is_hdr(drm_hdr::eotf_of(3)));
}

TEST(HdrEotf, UnknownEotfIsDistinctFromSdrAndCountsAsHdr) {
  EXPECT_EQ(drm_hdr::eotf_of(7), drm_hdr::eotf_t::unsupported);
  EXPECT_EQ(drm_hdr::eotf_of(0xff), drm_hdr::eotf_t::unsupported);
  EXPECT_TRUE(drm_hdr::eotf_is_hdr(drm_hdr::eotf_of(7)));
}
