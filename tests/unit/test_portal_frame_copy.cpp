/**
 * @file tests/unit/test_portal_frame_copy.cpp
 * @brief Copy rules between a PipeWire frame and a caller-owned image buffer.
 */
#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "src/platform/linux/portal_capture.h"

using namespace platf::linux_portal;

namespace {
  captured_frame_t
  make_frame(int width, int height, int stride, std::uint8_t value) {
    captured_frame_t frame;
    frame.width = width;
    frame.height = height;
    frame.stride = stride;
    frame.pixels.assign(static_cast<std::size_t>(stride) * static_cast<std::size_t>(height), value);
    return frame;
  }
}  // namespace

TEST(PortalFrameCopy, CopiesMatchingRows) {
  const auto frame = make_frame(4, 2, 16, 0x5a);
  std::vector<std::uint8_t> dst(32, 0);

  copy_frame_rows(dst.data(), 16, 2, frame);

  for (const auto byte : dst) {
    EXPECT_EQ(byte, 0x5a);
  }
}

TEST(PortalFrameCopy, TrimsPaddedSourceRows) {
  // The compositor hands out 8-byte rows but the image is 4 bytes wide: only the first 4 bytes of
  // each source row belong to the picture, the padding must not leak into the image.
  auto frame = make_frame(4, 2, 8, 0x11);
  for (std::size_t i = 0; i < frame.pixels.size(); ++i) {
    if (i % 8 >= 4) {
      frame.pixels[i] = 0xee;
    }
  }
  std::vector<std::uint8_t> dst(8, 0);

  copy_frame_rows(dst.data(), 4, 2, frame);

  for (const auto byte : dst) {
    EXPECT_EQ(byte, 0x11);
  }
}

TEST(PortalFrameCopy, ZeroFillsRowsTheFrameDoesNotCover) {
  const auto frame = make_frame(2, 2, 8, 0x33);
  std::vector<std::uint8_t> dst(32, 0xcc);

  copy_frame_rows(dst.data(), 8, 4, frame);

  for (std::size_t i = 0; i < 16; ++i) {
    EXPECT_EQ(dst[i], 0x33) << i;
  }
  for (std::size_t i = 16; i < dst.size(); ++i) {
    EXPECT_EQ(dst[i], 0x00) << i;
  }
}

TEST(PortalFrameCopy, PadsTruncatedFramesInsteadOfReadingPastThem) {
  auto frame = make_frame(4, 2, 16, 0x44);
  frame.pixels.resize(16 + 6);  // second row is only 6 bytes long
  std::vector<std::uint8_t> dst(32, 0xcc);

  copy_frame_rows(dst.data(), 16, 2, frame);

  for (std::size_t i = 0; i < 16; ++i) {
    EXPECT_EQ(dst[i], 0x44) << i;
  }
  for (std::size_t i = 0; i < 6; ++i) {
    EXPECT_EQ(dst[16 + i], 0x44) << i;
  }
  for (std::size_t i = 6; i < 16; ++i) {
    EXPECT_EQ(dst[16 + i], 0x00) << i;
  }
}

TEST(PortalFrameCopy, FallsBackToTheDestinationStrideForUnknownSourceStride) {
  // A producer that reports no stride still has packed rows; treat them as dense.
  captured_frame_t frame;
  frame.width = 4;
  frame.height = 1;
  frame.stride = 0;
  frame.pixels.assign(16, 0x77);
  std::vector<std::uint8_t> dst(16, 0);

  copy_frame_rows(dst.data(), 16, 1, frame);

  for (const auto byte : dst) {
    EXPECT_EQ(byte, 0x77);
  }
}

TEST(PortalFrameCopy, IgnoresNullOrDegenerateDestination) {
  const auto frame = make_frame(2, 2, 8, 0x22);
  std::vector<std::uint8_t> dst(16, 0xcc);

  copy_frame_rows(nullptr, 8, 2, frame);
  copy_frame_rows(dst.data(), 0, 2, frame);
  copy_frame_rows(dst.data(), 8, 0, frame);

  for (const auto byte : dst) {
    EXPECT_EQ(byte, 0xcc);
  }
}
