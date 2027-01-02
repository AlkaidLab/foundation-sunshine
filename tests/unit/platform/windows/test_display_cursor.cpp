/**
 * @file tests/unit/platform/windows/test_display_cursor.cpp
 * @brief Test Windows cursor image conversion.
 */
#ifdef _WIN32

  #include <algorithm>
  #include <cstdint>
  #include <cstring>
  #include <initializer_list>

  #include <src/platform/windows/display_cursor.h>
  #include <src/cursor_channel.h>

  #include "../../../tests_common.h"

namespace {
  util::buffer_t<std::uint8_t>
  make_buffer(std::initializer_list<std::uint8_t> bytes) {
    util::buffer_t<std::uint8_t> buffer(bytes.size());
    std::copy(bytes.begin(), bytes.end(), buffer.begin());
    return buffer;
  }

  std::uint32_t
  read_pixel(const util::buffer_t<std::uint8_t> &image, std::size_t index) {
    std::uint32_t pixel;
    std::memcpy(&pixel, image.begin() + index * sizeof(pixel), sizeof(pixel));
    return pixel;
  }

  void
  write_pixel(util::buffer_t<std::uint8_t> &image,
              std::size_t index,
              std::uint32_t pixel) {
    std::memcpy(image.begin() + index * sizeof(pixel), &pixel, sizeof(pixel));
  }
}  // namespace

TEST(WindowsCursorImage, IgnoresMonochromeMaskRowPadding) {
  DXGI_OUTDUPL_POINTER_SHAPE_INFO shape_info {};
  shape_info.Type = DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME;
  shape_info.Width = 9;
  shape_info.Height = 4;
  shape_info.Pitch = 4;

  const auto masks = make_buffer({
    0x80, 0x00, 0xFF, 0xFF,
    0x00, 0x00, 0xFF, 0xFF,
    0x80, 0x00, 0xFF, 0xFF,
    0xFF, 0x80, 0xFF, 0xFF,
  });

  const auto alpha = platf::dxgi::make_cursor_alpha_image(masks, shape_info);
  const auto xor_mask = platf::dxgi::make_cursor_xor_image(masks, shape_info);

  ASSERT_EQ(alpha.size(), 9u * 2u * sizeof(std::uint32_t));
  ASSERT_EQ(xor_mask.size(), alpha.size());

  EXPECT_EQ(read_pixel(alpha, 0), 0x00000000u);
  EXPECT_EQ(read_pixel(xor_mask, 0), 0xFFFFFFFFu);
  for (std::size_t column = 1; column < 9; ++column) {
    EXPECT_EQ(read_pixel(alpha, column), 0xFF000000u);
    EXPECT_EQ(read_pixel(xor_mask, column), 0x00000000u);
  }
  for (std::size_t column = 0; column < 9; ++column) {
    EXPECT_EQ(read_pixel(alpha, 9 + column), 0xFFFFFFFFu);
    EXPECT_EQ(read_pixel(xor_mask, 9 + column), 0x00000000u);
  }
}

TEST(WindowsCursorImage, PreservesMaskedColorPixelConversion) {
  DXGI_OUTDUPL_POINTER_SHAPE_INFO shape_info {};
  shape_info.Type = DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR;

  util::buffer_t<std::uint8_t> image(2 * sizeof(std::uint32_t));
  write_pixel(image, 0, 0x00112233u);
  write_pixel(image, 1, 0xFF445566u);

  const auto alpha = platf::dxgi::make_cursor_alpha_image(image, shape_info);
  const auto xor_mask = platf::dxgi::make_cursor_xor_image(image, shape_info);

  ASSERT_EQ(alpha.size(), image.size());
  ASSERT_EQ(xor_mask.size(), image.size());
  EXPECT_EQ(read_pixel(alpha, 0), 0xFF112233u);
  EXPECT_EQ(read_pixel(alpha, 1), 0x00000000u);
  EXPECT_EQ(read_pixel(xor_mask, 0), 0x00000000u);
  EXPECT_EQ(read_pixel(xor_mask, 1), 0xFF445566u);
}

TEST(WindowsCursorImage, MakesXorCursorVisibleOnLightAndDarkBackgrounds) {
  platf::dxgi::normalized_cursor_shape_t normalized;
  normalized.info.Width = 3;
  normalized.info.Height = 3;
  normalized.alpha = util::buffer_t<std::uint8_t>(9 * sizeof(std::uint32_t));
  normalized.xor_mask = util::buffer_t<std::uint8_t>(9 * sizeof(std::uint32_t));
  std::fill(normalized.alpha.begin(), normalized.alpha.end(), 0);
  std::fill(normalized.xor_mask.begin(), normalized.xor_mask.end(), 0);
  write_pixel(normalized.alpha, 0, 0xFF112233u);
  write_pixel(normalized.xor_mask, 4, 0xFFFFFFFFu);

  const auto local = platf::dxgi::make_local_cursor_image(normalized);

  ASSERT_EQ(local.size(), normalized.alpha.size());
  EXPECT_EQ(read_pixel(local, 0), 0xFF112233u);
  EXPECT_EQ(read_pixel(local, 4), 0xFFFFFFFFu);
  for (std::size_t index = 1; index < 9; ++index) {
    if (index != 4) {
      EXPECT_EQ(read_pixel(local, index), 0xFF000000u);
    }
  }
}

TEST(WindowsCursorImage, RejectsMalformedCursorShapes) {
  platf::dxgi::normalized_cursor_shape_t normalized;

  DXGI_OUTDUPL_POINTER_SHAPE_INFO monochrome {};
  monochrome.Type = DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME;
  monochrome.Width = 9;
  monochrome.Height = 4;
  monochrome.Pitch = 1;
  EXPECT_FALSE(platf::dxgi::normalize_cursor_shape(
    std::vector<std::uint8_t>(4),
    monochrome,
    true,
    normalized
  ));

  DXGI_OUTDUPL_POINTER_SHAPE_INFO color {};
  color.Type = DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR;
  color.Width = 2;
  color.Height = 2;
  color.Pitch = 8;
  EXPECT_FALSE(platf::dxgi::normalize_cursor_shape(
    std::vector<std::uint8_t>(15),
    color,
    true,
    normalized
  ));
}

TEST(WindowsCursorImage, UnrotatesVddColorCursorAtNinetyDegrees) {
  platf::dxgi::vdd_capture_t::cursor_snapshot cursor;
  cursor.valid = true;
  cursor.visible = true;
  cursor.shape_updated = true;
  cursor.x = 7;
  cursor.y = 11;
  cursor.width = 2;
  cursor.height = 3;
  cursor.pitch = 8;
  cursor.xhot = 0;
  cursor.yhot = 1;
  cursor.shape_type = 1;
  cursor.shape_buffer.resize(2u * 3u * 4u);
  for (std::uint8_t pixel = 0; pixel < 6; ++pixel) {
    cursor.shape_buffer[static_cast<std::size_t>(pixel) * 4u] =
      static_cast<std::uint8_t>(pixel + 1u);
  }

  ASSERT_TRUE(platf::dxgi::unrotate_vdd_cursor(
    cursor,
    DXGI_MODE_ROTATION_ROTATE90,
    720,
    1280));

  EXPECT_EQ(cursor.x, 706);
  EXPECT_EQ(cursor.y, 7);
  EXPECT_EQ(cursor.width, 3u);
  EXPECT_EQ(cursor.height, 2u);
  EXPECT_EQ(cursor.pitch, 12u);
  EXPECT_EQ(cursor.xhot, 1);
  EXPECT_EQ(cursor.yhot, 0);
  EXPECT_EQ(cursor.shape_buffer.size(), 24u);
  EXPECT_EQ((std::vector<std::uint8_t> {
              cursor.shape_buffer[0],
              cursor.shape_buffer[4],
              cursor.shape_buffer[8],
              cursor.shape_buffer[12],
              cursor.shape_buffer[16],
              cursor.shape_buffer[20],
            }),
    (std::vector<std::uint8_t> { 5, 3, 1, 6, 4, 2 }));
}

TEST(WindowsCursorImage, UnrotatesVddColorCursorAtOneHundredEightyDegrees) {
  platf::dxgi::vdd_capture_t::cursor_snapshot cursor;
  cursor.shape_updated = true;
  cursor.x = 7;
  cursor.y = 11;
  cursor.width = 2;
  cursor.height = 3;
  cursor.pitch = 8;
  cursor.xhot = 0;
  cursor.yhot = 1;
  cursor.shape_type = 1;
  cursor.shape_buffer.resize(2u * 3u * 4u);
  for (std::uint8_t pixel = 0; pixel < 6; ++pixel) {
    cursor.shape_buffer[static_cast<std::size_t>(pixel) * 4u] =
      static_cast<std::uint8_t>(pixel + 1u);
  }

  ASSERT_TRUE(platf::dxgi::unrotate_vdd_cursor(
    cursor,
    DXGI_MODE_ROTATION_ROTATE180,
    720,
    1280));

  EXPECT_EQ(cursor.x, 711);
  EXPECT_EQ(cursor.y, 1266);
  EXPECT_EQ(cursor.width, 2u);
  EXPECT_EQ(cursor.height, 3u);
  EXPECT_EQ(cursor.xhot, 1);
  EXPECT_EQ(cursor.yhot, 1);
  EXPECT_EQ((std::vector<std::uint8_t> {
              cursor.shape_buffer[0],
              cursor.shape_buffer[4],
              cursor.shape_buffer[8],
              cursor.shape_buffer[12],
              cursor.shape_buffer[16],
              cursor.shape_buffer[20],
            }),
    (std::vector<std::uint8_t> { 6, 5, 4, 3, 2, 1 }));
}

TEST(WindowsCursorImage, UnrotatesVddColorCursorAtTwoHundredSeventyDegrees) {
  platf::dxgi::vdd_capture_t::cursor_snapshot cursor;
  cursor.shape_updated = true;
  cursor.x = 7;
  cursor.y = 11;
  cursor.width = 2;
  cursor.height = 3;
  cursor.pitch = 8;
  cursor.xhot = 0;
  cursor.yhot = 1;
  cursor.shape_type = 1;
  cursor.shape_buffer.resize(2u * 3u * 4u);
  for (std::uint8_t pixel = 0; pixel < 6; ++pixel) {
    cursor.shape_buffer[static_cast<std::size_t>(pixel) * 4u] =
      static_cast<std::uint8_t>(pixel + 1u);
  }

  ASSERT_TRUE(platf::dxgi::unrotate_vdd_cursor(
    cursor,
    DXGI_MODE_ROTATION_ROTATE270,
    720,
    1280));

  EXPECT_EQ(cursor.x, 11);
  EXPECT_EQ(cursor.y, 1271);
  EXPECT_EQ(cursor.width, 3u);
  EXPECT_EQ(cursor.height, 2u);
  EXPECT_EQ(cursor.xhot, 1);
  EXPECT_EQ(cursor.yhot, 1);
  EXPECT_EQ((std::vector<std::uint8_t> {
              cursor.shape_buffer[0],
              cursor.shape_buffer[4],
              cursor.shape_buffer[8],
              cursor.shape_buffer[12],
              cursor.shape_buffer[16],
              cursor.shape_buffer[20],
            }),
    (std::vector<std::uint8_t> { 2, 4, 6, 1, 3, 5 }));
}

TEST(WindowsCursorImage, UnrotatesVddMonochromePlanesAtNinetyDegrees) {
  platf::dxgi::vdd_capture_t::cursor_snapshot cursor;
  cursor.shape_updated = true;
  cursor.width = 2;
  cursor.height = 4;
  cursor.pitch = 1;
  cursor.xhot = 1;
  cursor.yhot = 0;
  cursor.shape_type = 0;
  cursor.shape_buffer = { 0x80, 0x40, 0x40, 0x80 };

  ASSERT_TRUE(platf::dxgi::unrotate_vdd_cursor(
    cursor,
    DXGI_MODE_ROTATION_ROTATE90,
    720,
    1280));

  EXPECT_EQ(cursor.width, 2u);
  EXPECT_EQ(cursor.height, 4u);
  EXPECT_EQ(cursor.pitch, 1u);
  EXPECT_EQ(cursor.xhot, 1);
  EXPECT_EQ(cursor.yhot, 1);
  EXPECT_EQ(cursor.shape_buffer, (std::vector<std::uint8_t> { 0x40, 0x80, 0x80, 0x40 }));
}

TEST(WindowsCursorImage, UnrotatesVddPortraitPointerPositionAndHotspot) {
  struct sample_t {
    INT32 pointer_x;
    INT32 pointer_y;
    INT32 panel_left;
    INT32 panel_top;
  };

  for (const auto &sample : {
         sample_t { 360, 640, 639, 328 },
         sample_t { 620, 100, 99, 68 },
         sample_t { 100, 1180, 1179, 588 },
       }) {
    platf::dxgi::vdd_capture_t::cursor_snapshot cursor;
    cursor.x = sample.panel_left;
    cursor.y = sample.panel_top;
    cursor.width = 32;
    cursor.height = 32;
    cursor.xhot = 1;
    cursor.yhot = 31;
    cursor.shape_type = 1;

    ASSERT_TRUE(platf::dxgi::unrotate_vdd_cursor(
      cursor,
      DXGI_MODE_ROTATION_ROTATE90,
      720,
      1280));

    EXPECT_EQ(cursor.x, sample.pointer_x);
    EXPECT_EQ(cursor.y, sample.pointer_y - 1);
    EXPECT_EQ(cursor.xhot, 0);
    EXPECT_EQ(cursor.yhot, 1);
    EXPECT_EQ(cursor.x + cursor.xhot, sample.pointer_x);
    EXPECT_EQ(cursor.y + cursor.yhot, sample.pointer_y);
  }
}

TEST(WindowsCursorImage, RepublishesDesktopDuplicationShapeOnLocalModeActivation) {
  constexpr std::uint32_t session_id = 0xDDC00001u;
  struct session_guard_t {
    std::uint32_t session_id;

    ~session_guard_t() {
      cursor_channel::remove_session(session_id);
    }
  } session_guard {session_id};
  cursor_channel::set_session_enabled(session_id, true);

  platf::dxgi::duplication_t duplication;
  auto &cursor = duplication.cursor;
  cursor.visible = true;
  cursor.shape_id = 7;
  cursor.shape_info.Type = DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR;
  cursor.shape_info.Width = 2;
  cursor.shape_info.Height = 1;
  cursor.shape_info.Pitch = 12;
  cursor.shape_info.HotSpot.x = 1;
  cursor.shape_info.HotSpot.y = 0;
  cursor.img_data = {
    0x33, 0x22, 0x11, 0xFF,
    0x66, 0x55, 0x44, 0xFF,
    0xEE, 0xEE, 0xEE, 0xEE,
  };

  ASSERT_TRUE(platf::dxgi::sync_local_cursor_mode(duplication));

  cursor_channel::snapshot_t published;
  ASSERT_TRUE(cursor_channel::copy_latest(0, published));
  EXPECT_TRUE(published.visible);
  EXPECT_TRUE(published.has_shape);
  EXPECT_EQ(published.shape_id, 7u);
  EXPECT_EQ(published.width, 2u);
  EXPECT_EQ(published.height, 1u);
  EXPECT_EQ(published.hotspot_x, 1);
  EXPECT_EQ(published.hotspot_y, 0);
  EXPECT_EQ(published.bgra, (std::vector<std::uint8_t> {
    0x33, 0x22, 0x11, 0xFF,
    0x66, 0x55, 0x44, 0xFF,
  }));

  EXPECT_TRUE(platf::dxgi::sync_local_cursor_mode(duplication));
  cursor_channel::snapshot_t duplicate;
  EXPECT_FALSE(cursor_channel::copy_latest(published.revision, duplicate));
}

#endif
