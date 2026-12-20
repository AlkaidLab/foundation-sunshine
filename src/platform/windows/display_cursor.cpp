/**
 * @file src/platform/windows/display_cursor.cpp
 * @brief See display_cursor.h.
 */
#include "display_cursor.h"

#include <cstring>
#include <limits>
#include <utility>
#include <vector>

#include "src/cursor_channel.h"
#include "src/logging.h"

namespace platf::dxgi {
  using namespace std::literals;

  namespace {
    enum class monochrome_layer_e {
      alpha,
      xor_mask,
    };

    bool
    make_dxgi_shape_info(const vdd_capture_t::cursor_snapshot &cursor,
                         DXGI_OUTDUPL_POINTER_SHAPE_INFO &shape_info) {
      shape_info = {};
      switch (cursor.shape_type) {
        case 0:
          shape_info.Type = DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME;
          break;
        case 1:
          shape_info.Type = DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR;
          break;
        case 2:
          shape_info.Type = DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR;
          break;
        default:
          return false;
      }
      shape_info.Width = cursor.width;
      shape_info.Height = cursor.height;
      shape_info.Pitch = cursor.pitch;
      shape_info.HotSpot.x = cursor.xhot;
      shape_info.HotSpot.y = cursor.yhot;
      return true;
    }

    template<typename Transform>
    bool
    transform_cursor_pixels(util::buffer_t<std::uint8_t> &cursor_img,
                            Transform transform) {
      if (cursor_img.size() % sizeof(std::uint32_t) != 0) {
        return false;
      }

      for (std::size_t offset = 0; offset < cursor_img.size(); offset += sizeof(std::uint32_t)) {
        std::uint32_t pixel;
        std::memcpy(&pixel, std::begin(cursor_img) + offset, sizeof(pixel));
        transform(pixel);
        std::memcpy(std::begin(cursor_img) + offset, &pixel, sizeof(pixel));
      }
      return true;
    }

    util::buffer_t<std::uint8_t>
    make_monochrome_cursor_image(const util::buffer_t<std::uint8_t> &img_data,
                                 DXGI_OUTDUPL_POINTER_SHAPE_INFO shape_info,
                                 monochrome_layer_e layer) {
      constexpr std::uint32_t black = 0xFF000000;
      constexpr std::uint32_t white = 0xFFFFFFFF;
      constexpr std::uint32_t transparent = 0;

      if ((shape_info.Height & 1u) != 0) {
        return {};
      }
      shape_info.Height /= 2;

      const std::size_t mask_row_bytes =
        (static_cast<std::size_t>(shape_info.Width) + 7u) / 8u;
      if (shape_info.Pitch < mask_row_bytes) {
        return {};
      }

      const std::size_t mask_bytes =
        static_cast<std::size_t>(shape_info.Pitch) * shape_info.Height;
      if (mask_bytes > img_data.size() ||
          mask_bytes > img_data.size() - mask_bytes) {
        return {};
      }

      util::buffer_t<std::uint8_t> cursor_img {
        static_cast<std::size_t>(shape_info.Width) * shape_info.Height * 4u
      };
      for (std::size_t row = 0; row < shape_info.Height; ++row) {
        const auto and_row = std::begin(img_data) + row * shape_info.Pitch;
        const auto xor_row = std::begin(img_data) + mask_bytes + row * shape_info.Pitch;
        for (std::size_t column = 0; column < shape_info.Width; ++column) {
          const std::uint8_t bit = static_cast<std::uint8_t>(1u << (7u - column % 8u));
          const std::size_t mask_offset = column / 8u;
          const auto color_type =
            ((and_row[mask_offset] & bit) ? 1 : 0) +
            ((xor_row[mask_offset] & bit) ? 2 : 0);

          std::uint32_t pixel;
          if (layer == monochrome_layer_e::xor_mask) {
            pixel = color_type == 3 ? white : transparent;
          }
          else {
            switch (color_type) {
              case 0:
                pixel = black;
                break;
              case 2:
                pixel = white;
                break;
              default:
                pixel = transparent;
                break;
            }
          }

          const std::size_t pixel_offset =
            (row * shape_info.Width + column) * sizeof(pixel);
          std::memcpy(std::begin(cursor_img) + pixel_offset, &pixel, sizeof(pixel));
        }
      }
      return cursor_img;
    }
  }  // namespace

  util::buffer_t<std::uint8_t>
  make_cursor_xor_image(const util::buffer_t<std::uint8_t> &img_data,
                        DXGI_OUTDUPL_POINTER_SHAPE_INFO shape_info) {
    constexpr std::uint32_t transparent = 0;

    switch (shape_info.Type) {
      case DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR:
        return {};
      case DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR: {
        util::buffer_t<std::uint8_t> cursor_img = img_data;
        if (!transform_cursor_pixels(cursor_img, [=](std::uint32_t &pixel) {
          auto alpha = (std::uint8_t) ((pixel >> 24) & 0xFF);
          if (alpha == 0x00) {
            pixel = transparent;
          }
          else if (alpha != 0xFF) {
            BOOST_LOG(warning) << "Illegal alpha value in masked color cursor: " << alpha;
          }
        })) {
          return {};
        }
        return cursor_img;
      }
      case DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME:
        return make_monochrome_cursor_image(
          img_data,
          shape_info,
          monochrome_layer_e::xor_mask
        );
      default:
        BOOST_LOG(error) << "Invalid cursor shape type: " << shape_info.Type;
        return {};
    }
  }

  util::buffer_t<std::uint8_t>
  make_cursor_alpha_image(const util::buffer_t<std::uint8_t> &img_data,
                          DXGI_OUTDUPL_POINTER_SHAPE_INFO shape_info) {
    constexpr std::uint32_t transparent = 0;

    switch (shape_info.Type) {
      case DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR: {
        util::buffer_t<std::uint8_t> cursor_img = img_data;
        if (!transform_cursor_pixels(cursor_img, [=](std::uint32_t &pixel) {
          auto alpha = (std::uint8_t) ((pixel >> 24) & 0xFF);
          if (alpha == 0xFF) {
            pixel = transparent;
          }
          else if (alpha == 0x00) {
            pixel |= 0xFF000000;
          }
          else {
            BOOST_LOG(warning) << "Illegal alpha value in masked color cursor: " << alpha;
          }
        })) {
          return {};
        }
        return cursor_img;
      }
      case DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR:
        return img_data;
      case DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME:
        return make_monochrome_cursor_image(
          img_data,
          shape_info,
          monochrome_layer_e::alpha
        );
      default:
        BOOST_LOG(error) << "Invalid cursor shape type: " << shape_info.Type;
        return {};
    }
  }

  namespace {
    std::vector<bool>
    compute_invert_mask(const normalized_cursor_shape_t &normalized,
                        util::buffer_t<std::uint8_t> &local,
                        std::size_t pixel_count) {
      std::vector<bool> invert_pixel(pixel_count, false);
      constexpr std::uint32_t white = 0xFFFFFFFFu;
      for (std::size_t index = 0; index < pixel_count; ++index) {
        std::uint32_t xor_pixel;
        std::memcpy(
          &xor_pixel,
          std::begin(normalized.xor_mask) + index * sizeof(xor_pixel),
          sizeof(xor_pixel)
        );
        if ((xor_pixel & 0x00FFFFFFu) != 0) {
          invert_pixel[index] = true;
          std::memcpy(
            std::begin(local) + index * sizeof(white),
            &white,
            sizeof(white)
          );
        }
      }
      return invert_pixel;
    }

    void
    draw_invert_outline(const normalized_cursor_shape_t &normalized,
                        util::buffer_t<std::uint8_t> &local,
                        const std::vector<bool> &invert_pixel,
                        std::size_t height) {
      constexpr std::uint32_t black = 0xFF000000u;
      for (std::size_t index = 0; index < invert_pixel.size(); ++index) {
        if (!invert_pixel[index]) {
          continue;
        }
        const std::size_t x = index % normalized.info.Width;
        const std::size_t y = index / normalized.info.Width;
        for (int dy = -1; dy <= 1; ++dy) {
          for (int dx = -1; dx <= 1; ++dx) {
            const auto nx = static_cast<std::int64_t>(x) + dx;
            const auto ny = static_cast<std::int64_t>(y) + dy;
            if (nx < 0 || ny < 0 ||
                nx >= static_cast<std::int64_t>(normalized.info.Width) ||
                ny >= static_cast<std::int64_t>(height)) {
              continue;
            }
            const std::size_t neighbor =
              static_cast<std::size_t>(ny) * normalized.info.Width +
              static_cast<std::size_t>(nx);
            if (invert_pixel[neighbor]) {
              continue;
            }
            std::uint32_t alpha_pixel;
            std::memcpy(
              &alpha_pixel,
              std::begin(normalized.alpha) + neighbor * sizeof(alpha_pixel),
              sizeof(alpha_pixel)
            );
            if ((alpha_pixel & 0xFF000000u) == 0) {
              std::memcpy(
                std::begin(local) + neighbor * sizeof(black),
                &black,
                sizeof(black)
              );
            }
          }
        }
      }
    }
  }  // namespace

  util::buffer_t<std::uint8_t>
  make_local_cursor_image(const normalized_cursor_shape_t &normalized) {
    if (normalized.xor_mask.size() == 0) {
      return normalized.alpha;
    }
    if (normalized.alpha.size() != normalized.xor_mask.size() ||
        normalized.info.Width == 0 ||
        normalized.alpha.size() % sizeof(std::uint32_t) != 0) {
      return {};
    }

    const std::size_t pixel_count =
      normalized.alpha.size() / sizeof(std::uint32_t);
    if (pixel_count % normalized.info.Width != 0) {
      return {};
    }

    util::buffer_t<std::uint8_t> local = normalized.alpha;
    const auto invert_pixel = compute_invert_mask(normalized, local, pixel_count);
    draw_invert_outline(
      normalized,
      local,
      invert_pixel,
      pixel_count / normalized.info.Width
    );
    return local;
  }

  bool
  set_cursor_texture(device_t::pointer device,
                     gpu_cursor_t &cursor,
                     util::buffer_t<std::uint8_t> &&cursor_img,
                     DXGI_OUTDUPL_POINTER_SHAPE_INFO &shape_info) {
    if (cursor_img.size() == 0) {
      cursor.input_res.reset();
      cursor.set_texture(0, 0, nullptr);
      return true;
    }

    D3D11_SUBRESOURCE_DATA data {
      std::begin(cursor_img),
      4 * shape_info.Width,
      0
    };

    D3D11_TEXTURE2D_DESC texture_desc {};
    texture_desc.Width = shape_info.Width;
    texture_desc.Height = static_cast<UINT>(cursor_img.size() / data.SysMemPitch);
    texture_desc.MipLevels = 1;
    texture_desc.ArraySize = 1;
    texture_desc.SampleDesc.Count = 1;
    texture_desc.Usage = D3D11_USAGE_IMMUTABLE;
    texture_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    texture_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    texture2d_t texture;
    auto status = device->CreateTexture2D(&texture_desc, &data, &texture);
    if (FAILED(status)) {
      BOOST_LOG(error) << "Failed to create mouse texture [0x"sv
                       << util::hex(status).to_string_view() << ']';
      return false;
    }

    cursor.input_res.reset();
    status = device->CreateShaderResourceView(texture.get(), nullptr, &cursor.input_res);
    if (FAILED(status)) {
      BOOST_LOG(error) << "Failed to create cursor shader resource view [0x"sv
                       << util::hex(status).to_string_view() << ']';
      return false;
    }

    cursor.set_texture(texture_desc.Width, texture_desc.Height, std::move(texture));
    return true;
  }

  bool
  local_cursor_mode_active() {
    return cursor_channel::local_mode_active();
  }

  bool
  normalize_cursor_shape(const std::vector<std::uint8_t> &shape_buffer,
                         DXGI_OUTDUPL_POINTER_SHAPE_INFO shape_info,
                         bool include_xor,
                         normalized_cursor_shape_t &normalized) {
    normalized = {};
    if (shape_buffer.empty() || shape_info.Width == 0 ||
        shape_info.Height == 0 || shape_info.Pitch == 0) {
      return false;
    }

    switch (shape_info.Type) {
      case DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME:
        if ((shape_info.Height & 1u) != 0 ||
            (static_cast<std::uint64_t>(shape_info.Width) + 7u) / 8u >
              shape_info.Pitch) {
          return false;
        }
        break;
      case DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR:
      case DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR:
        break;
      default:
        return false;
    }

    normalized.info = shape_info;
    const bool color_shape =
      shape_info.Type != DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME;
    if (color_shape &&
        shape_info.Width > std::numeric_limits<UINT32>::max() / 4u) {
      return false;
    }
    const UINT32 packed_pitch =
      color_shape ? shape_info.Width * 4u : shape_info.Pitch;
    if (color_shape && shape_info.Pitch < packed_pitch) {
      return false;
    }

    const std::size_t source_size =
      static_cast<std::size_t>(shape_info.Pitch) * shape_info.Height;
    const std::size_t packed_size =
      static_cast<std::size_t>(packed_pitch) * shape_info.Height;
    if (shape_buffer.size() < source_size) {
      return false;
    }

    util::buffer_t<std::uint8_t> img_data(packed_size);
    if (color_shape && shape_info.Pitch != packed_pitch) {
      for (UINT32 row = 0; row < shape_info.Height; ++row) {
        std::memcpy(
          std::begin(img_data) + static_cast<std::size_t>(row) * packed_pitch,
          shape_buffer.data() + static_cast<std::size_t>(row) * shape_info.Pitch,
          packed_pitch
        );
      }
      normalized.info.Pitch = packed_pitch;
    }
    else {
      std::memcpy(std::begin(img_data), shape_buffer.data(), packed_size);
    }

    normalized.alpha = make_cursor_alpha_image(img_data, normalized.info);
    const UINT32 output_height =
      normalized.info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME ?
        normalized.info.Height / 2u : normalized.info.Height;
    if (normalized.alpha.size() !=
        static_cast<std::size_t>(normalized.info.Width) * output_height * 4u) {
      return false;
    }

    if (include_xor) {
      normalized.xor_mask = make_cursor_xor_image(img_data, normalized.info);
    }
    return true;
  }

  bool
  normalize_cursor_shape(const vdd_capture_t::cursor_snapshot &cursor,
                         bool include_xor,
                         normalized_cursor_shape_t &normalized) {
    DXGI_OUTDUPL_POINTER_SHAPE_INFO shape_info {};
    if (!make_dxgi_shape_info(cursor, shape_info)) {
      return false;
    }
    return normalize_cursor_shape(
      cursor.shape_buffer,
      shape_info,
      include_xor,
      normalized
    );
  }

  bool
  unrotate_vdd_cursor(vdd_capture_t::cursor_snapshot &cursor,
    DXGI_MODE_ROTATION display_rotation,
    UINT32 display_width,
    UINT32 display_height) {
    if (display_rotation == DXGI_MODE_ROTATION_UNSPECIFIED ||
        display_rotation == DXGI_MODE_ROTATION_IDENTITY) {
      return true;
    }
    if (display_rotation != DXGI_MODE_ROTATION_ROTATE90 &&
        display_rotation != DXGI_MODE_ROTATION_ROTATE180 &&
        display_rotation != DXGI_MODE_ROTATION_ROTATE270) {
      return false;
    }

    constexpr UINT32 monochrome_shape_type = 0;
    constexpr UINT32 color_shape_type = 1;
    constexpr UINT32 masked_color_shape_type = 2;
    const bool monochrome = cursor.shape_type == monochrome_shape_type;
    if (!monochrome && cursor.shape_type != color_shape_type &&
        cursor.shape_type != masked_color_shape_type) {
      return false;
    }
    if (monochrome && (cursor.height & 1u) != 0u) {
      return false;
    }

    const UINT32 source_width = cursor.width;
    const UINT32 source_height = monochrome ? cursor.height / 2u : cursor.height;
    const bool quarter_turn =
      display_rotation == DXGI_MODE_ROTATION_ROTATE90 ||
      display_rotation == DXGI_MODE_ROTATION_ROTATE270;
    const UINT32 destination_width = quarter_turn ? source_height : source_width;
    const UINT32 destination_height = quarter_turn ? source_width : source_height;
    const UINT32 destination_shape_height = monochrome ? destination_height * 2u : destination_height;
    const UINT32 destination_pitch = monochrome ?
                                       (destination_width + 7u) / 8u :
                                       destination_width * 4u;

    const auto to_int32 = [](std::int64_t value, INT32 &result) {
      if (value < std::numeric_limits<INT32>::min() ||
          value > std::numeric_limits<INT32>::max()) {
        return false;
      }
      result = static_cast<INT32>(value);
      return true;
    };

    std::int64_t destination_x = cursor.x;
    std::int64_t destination_y = cursor.y;
    std::int64_t destination_hot_x = cursor.xhot;
    std::int64_t destination_hot_y = cursor.yhot;
    // Invert the desktop-to-output mappings used by gpu_cursor_t::update_viewport.
    switch (display_rotation) {
      case DXGI_MODE_ROTATION_ROTATE90:
        destination_x = static_cast<std::int64_t>(display_width) - source_height - cursor.y;
        destination_y = cursor.x;
        if (source_width != 0 && source_height != 0) {
          destination_hot_x = static_cast<std::int64_t>(source_height) - 1 - cursor.yhot;
          destination_hot_y = cursor.xhot;
        }
        break;
      case DXGI_MODE_ROTATION_ROTATE180:
        destination_x = static_cast<std::int64_t>(display_width) - source_width - cursor.x;
        destination_y = static_cast<std::int64_t>(display_height) - source_height - cursor.y;
        if (source_width != 0 && source_height != 0) {
          destination_hot_x = static_cast<std::int64_t>(source_width) - 1 - cursor.xhot;
          destination_hot_y = static_cast<std::int64_t>(source_height) - 1 - cursor.yhot;
        }
        break;
      case DXGI_MODE_ROTATION_ROTATE270:
        destination_x = cursor.y;
        destination_y = static_cast<std::int64_t>(display_height) - source_width - cursor.x;
        if (source_width != 0 && source_height != 0) {
          destination_hot_x = cursor.yhot;
          destination_hot_y = static_cast<std::int64_t>(source_width) - 1 - cursor.xhot;
        }
        break;
      default:
        return false;
    }

    INT32 converted_x = 0;
    INT32 converted_y = 0;
    INT32 converted_hot_x = 0;
    INT32 converted_hot_y = 0;
    if (!to_int32(destination_x, converted_x) ||
        !to_int32(destination_y, converted_y) ||
        !to_int32(destination_hot_x, converted_hot_x) ||
        !to_int32(destination_hot_y, converted_hot_y)) {
      return false;
    }

    std::vector<std::uint8_t> destination_buffer;
    if (!cursor.shape_buffer.empty()) {
      if (source_width == 0 || source_height == 0 || cursor.pitch == 0) {
        return false;
      }

      const std::uint64_t source_pitch = cursor.pitch;
      const std::uint64_t required_pitch = monochrome ?
                                             (static_cast<std::uint64_t>(source_width) + 7u) / 8u :
                                             static_cast<std::uint64_t>(source_width) * 4u;
      const std::uint64_t source_bytes = source_pitch * cursor.height;
      if (source_pitch < required_pitch || source_bytes > cursor.shape_buffer.size()) {
        return false;
      }

      const std::uint64_t destination_bytes =
        static_cast<std::uint64_t>(destination_pitch) * destination_shape_height;
      if (destination_bytes > std::numeric_limits<std::size_t>::max()) {
        return false;
      }
      destination_buffer.resize(static_cast<std::size_t>(destination_bytes));

      const auto map_pixel = [&](UINT32 source_x, UINT32 source_y,
                               UINT32 &destination_pixel_x,
                               UINT32 &destination_pixel_y) {
        // Hotspot and pixels use point coordinates. Cursor position above uses its full bounds.
        switch (display_rotation) {
          case DXGI_MODE_ROTATION_ROTATE90:
            destination_pixel_x = source_height - 1u - source_y;
            destination_pixel_y = source_x;
            return;
          case DXGI_MODE_ROTATION_ROTATE180:
            destination_pixel_x = source_width - 1u - source_x;
            destination_pixel_y = source_height - 1u - source_y;
            return;
          case DXGI_MODE_ROTATION_ROTATE270:
            destination_pixel_x = source_y;
            destination_pixel_y = source_width - 1u - source_x;
            return;
          default:
            return;
        }
      };

      if (monochrome) {
        // DXGI monochrome shapes store their AND and XOR masks as two stacked planes.
        const std::size_t source_plane_bytes =
          static_cast<std::size_t>(cursor.pitch) * source_height;
        const std::size_t destination_plane_bytes =
          static_cast<std::size_t>(destination_pitch) * destination_height;
        for (UINT32 plane = 0; plane < 2; ++plane) {
          for (UINT32 source_y = 0; source_y < source_height; ++source_y) {
            const std::size_t source_row =
              static_cast<std::size_t>(plane) * source_plane_bytes +
              static_cast<std::size_t>(source_y) * cursor.pitch;
            for (UINT32 source_x = 0; source_x < source_width; ++source_x) {
              const auto source_byte = cursor.shape_buffer[source_row + source_x / 8u];
              const auto source_bit = static_cast<std::uint8_t>(1u << (7u - source_x % 8u));
              if ((source_byte & source_bit) == 0u) {
                continue;
              }

              UINT32 destination_pixel_x = 0;
              UINT32 destination_pixel_y = 0;
              map_pixel(source_x, source_y, destination_pixel_x, destination_pixel_y);
              const std::size_t destination_row =
                static_cast<std::size_t>(plane) * destination_plane_bytes +
                static_cast<std::size_t>(destination_pixel_y) * destination_pitch;
              destination_buffer[destination_row + destination_pixel_x / 8u] |=
                static_cast<std::uint8_t>(1u << (7u - destination_pixel_x % 8u));
            }
          }
        }
      }
      else {
        for (UINT32 source_y = 0; source_y < source_height; ++source_y) {
          for (UINT32 source_x = 0; source_x < source_width; ++source_x) {
            UINT32 destination_pixel_x = 0;
            UINT32 destination_pixel_y = 0;
            map_pixel(source_x, source_y, destination_pixel_x, destination_pixel_y);
            const std::size_t source_offset =
              static_cast<std::size_t>(source_y) * cursor.pitch + source_x * 4u;
            const std::size_t destination_offset =
              (static_cast<std::size_t>(destination_pixel_y) * destination_width +
                destination_pixel_x) *
              4u;
            std::memcpy(
              destination_buffer.data() + destination_offset,
              cursor.shape_buffer.data() + source_offset,
              4u);
          }
        }
      }
    }

    cursor.x = converted_x;
    cursor.y = converted_y;
    cursor.xhot = converted_hot_x;
    cursor.yhot = converted_hot_y;
    cursor.width = destination_width;
    cursor.height = destination_shape_height;
    cursor.pitch = destination_pitch;
    cursor.shape_buffer = std::move(destination_buffer);
    return true;
  }

  namespace {
    bool
    publish_local_cursor(bool visible,
                         bool shape_updated,
                         std::uint32_t shape_id,
                         const std::vector<std::uint8_t> &shape_buffer,
                         DXGI_OUTDUPL_POINTER_SHAPE_INFO shape_info) {
      cursor_channel::publish_visibility(visible, shape_id);
      if (!shape_updated) {
        return false;
      }

      const bool empty_hidden_shape = !visible &&
                                      shape_buffer.empty() &&
                                      shape_info.Width == 0 &&
                                      shape_info.Height == 0;
      if (empty_hidden_shape) {
        return true;
      }
      if (shape_buffer.empty() || shape_info.Width == 0 || shape_info.Height == 0) {
        return false;
      }

      normalized_cursor_shape_t normalized;
      if (!normalize_cursor_shape(shape_buffer, shape_info, true, normalized)) {
        return false;
      }
      const UINT32 output_height =
        normalized.info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME ?
          normalized.info.Height / 2u : normalized.info.Height;
      const bool valid_hotspot = normalized.info.HotSpot.x >= 0 &&
                                 normalized.info.HotSpot.y >= 0 &&
                                 normalized.info.HotSpot.x < static_cast<LONG>(normalized.info.Width) &&
                                 normalized.info.HotSpot.y < static_cast<LONG>(output_height);
      if (!valid_hotspot ||
          normalized.info.Width > std::numeric_limits<std::uint16_t>::max() ||
          output_height > std::numeric_limits<std::uint16_t>::max() ||
          normalized.info.HotSpot.x > std::numeric_limits<std::int16_t>::max() ||
          normalized.info.HotSpot.y > std::numeric_limits<std::int16_t>::max()) {
        return false;
      }

      const auto local_image = make_local_cursor_image(normalized);
      if (local_image.size() == 0) {
        return false;
      }
      std::vector<std::uint8_t> bgra(
        std::begin(local_image),
        std::end(local_image)
      );
      cursor_channel::publish_shape(
        visible,
        shape_id,
        static_cast<std::uint16_t>(normalized.info.Width),
        static_cast<std::uint16_t>(output_height),
        static_cast<std::int16_t>(normalized.info.HotSpot.x),
        static_cast<std::int16_t>(normalized.info.HotSpot.y),
        std::move(bgra)
      );
      return true;
    }
  }  // namespace

  bool
  publish_local_cursor(const vdd_capture_t::cursor_snapshot &cursor) {
    DXGI_OUTDUPL_POINTER_SHAPE_INFO shape_info {};
    if (!make_dxgi_shape_info(cursor, shape_info)) {
      cursor_channel::publish_visibility(cursor.visible, cursor.shape_id);
      return false;
    }
    return publish_local_cursor(
      cursor.visible,
      cursor.shape_updated,
      cursor.shape_id,
      cursor.shape_buffer,
      shape_info
    );
  }

  bool
  publish_local_cursor(const cursor_t &cursor, bool shape_updated) {
    return publish_local_cursor(
      cursor.visible,
      shape_updated,
      cursor.shape_id,
      cursor.img_data,
      cursor.shape_info
    );
  }

  bool
  sync_local_cursor_mode(duplication_t &duplication) {
    const bool active = local_cursor_mode_active();
    if (active && !duplication.local_cursor_mode_was_active) {
      publish_local_cursor(duplication.cursor, true);
    }
    duplication.local_cursor_mode_was_active = active;
    return active;
  }
}  // namespace platf::dxgi
