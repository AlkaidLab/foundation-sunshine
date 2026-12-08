/**
 * @file src/nvenc/linux/nvenc_device.cpp
 * @brief Definitions for the Linux platform encode device feeding the native NVENC encoder.
 */
#include "nvenc_device.h"

#include "../common_impl/nvenc_utils.h"

extern "C" {
  #include <libavutil/frame.h>
  #include <libavutil/pixfmt.h>
  #include <libswscale/swscale.h>
}

#include <array>

#include <config.h>

namespace nvenc {

  namespace {
    AVPixelFormat
    staging_format_for(platf::pix_fmt_e format) {
      switch (format) {
        case platf::pix_fmt_e::nv12:
          return AV_PIX_FMT_NV12;
        case platf::pix_fmt_e::p010:
          return AV_PIX_FMT_P010;
        case platf::pix_fmt_e::yuv444p16:
          return AV_PIX_FMT_YUV444P16;
        case platf::pix_fmt_e::ayuv:
          // 8-bit 4:4:4 arrives as AYUV but swscale writes planar YUV444P for the encoder.
          return AV_PIX_FMT_YUV444P;
        default:
          return AV_PIX_FMT_NONE;
      }
    }

    int
    matrix_coefficients(video::colorspace_e colorspace) {
      switch (colorspace) {
        case video::colorspace_e::rec601:
          return SWS_CS_ITU601;
        case video::colorspace_e::bt2020:
        case video::colorspace_e::bt2020hlg:
        case video::colorspace_e::bt2020sdr:
          return SWS_CS_BT2020;
        default:
          return SWS_CS_ITU709;
      }
    }

    /**
     * @brief Bytes per row that `nvenc_cuda::compute_input_layout()` expects for a plane.
     */
    std::size_t
    plane_row_bytes(platf::pix_fmt_e format, int width) {
      switch (format) {
        case platf::pix_fmt_e::nv12:
        case platf::pix_fmt_e::ayuv:
          return static_cast<std::size_t>(width);
        case platf::pix_fmt_e::p010:
        case platf::pix_fmt_e::yuv444p16:
          return static_cast<std::size_t>(width) * 2;
        default:
          return 0;
      }
    }
  }

  nvenc_device_t::nvenc_device_t(platf::pix_fmt_e format):
      format(format) {}

  nvenc_device_t::~nvenc_device_t() {
    sws_freeContext(sws);
    av_frame_free(&staging);
  }

  bool
  nvenc_device_t::init_encoder(const ::video::config_t &client_config, const ::video::sunshine_colorspace_t &colorspace, bool is_probe) {
    auto created = std::make_unique<nvenc_cuda>();
    if (!created->create_encoder(config::video.nv, client_config, colorspace, format, is_probe)) {
      return false;
    }

    encoder = std::move(created);
    nvenc = encoder.get();
    if (!prepare_conversion(client_config.width, client_config.height, colorspace)) {
      encoder.reset();
      nvenc = nullptr;
      return false;
    }
    return true;
  }

  bool
  nvenc_device_t::prepare_conversion(int width, int height, const ::video::sunshine_colorspace_t &colorspace) {
    encoded_width = width;
    encoded_height = height;
    staged_colorspace = colorspace;
    staging_format = staging_format_for(format);
    if (staging_format == AV_PIX_FMT_NONE || !encoder) {
      BOOST_LOG(error) << "NvEnc: no staging pixel format for the negotiated input format";
      return false;
    }
    if (encoder->input_pitch() < plane_row_bytes(format, width)) {
      BOOST_LOG(error) << "NvEnc: encoder input pitch too small for the negotiated format";
      return false;
    }

    av_frame_free(&staging);
    staging = av_frame_alloc();
    if (!staging) {
      return false;
    }
    staging->format = staging_format;
    staging->width = width;
    staging->height = height;
    if (av_frame_get_buffer(staging, 32) < 0) {
      BOOST_LOG(error) << "NvEnc: couldn't allocate the staging frame";
      av_frame_free(&staging);
      return false;
    }

    // Captured desktop images are full-range RGB; the encoder gets the negotiated matrix and range.
    sws_freeContext(sws);
    sws = sws_getContext(width, height, AV_PIX_FMT_BGRA,
      width, height, staging_format,
      SWS_POINT, nullptr, nullptr, nullptr);
    if (!sws) {
      BOOST_LOG(error) << "NvEnc: couldn't create the conversion context";
      return false;
    }
    const int *coefficients = sws_getCoefficients(matrix_coefficients(staged_colorspace.colorspace));
    sws_setColorspaceDetails(sws, coefficients, 1, coefficients, staged_colorspace.full_range ? 1 : 0, 0, 1 << 16, 1 << 16);
    return true;
  }

  AVPixelFormat
  nvenc_device_t::source_pixel_format(const platf::img_t &img) {
    switch (img.pixel_pitch) {
      case 4:
        return AV_PIX_FMT_BGRA;
      case 3:
        return AV_PIX_FMT_BGR24;
      default:
        return AV_PIX_FMT_NONE;
    }
  }

  int
  nvenc_device_t::convert(platf::img_t &img) {
    if (!encoder || !staging || !sws) {
      return -1;
    }
    if (!img.data) {
      // CUDA capture frames are device memory; that backend needs the kernel path, not a host upload.
      BOOST_LOG(error) << "NvEnc: the captured image is not host-visible";
      return -1;
    }

    const auto source_format = source_pixel_format(img);
    if (source_format == AV_PIX_FMT_NONE) {
      BOOST_LOG(error) << "NvEnc: unsupported captured pixel pitch " << img.pixel_pitch;
      return -1;
    }

    if (img.width != encoded_width || img.height != encoded_height) {
      sws_freeContext(sws);
      sws = sws_getContext(img.width, img.height, source_format,
        encoded_width, encoded_height, staging_format,
        SWS_POINT, nullptr, nullptr, nullptr);
      if (!sws) {
        BOOST_LOG(error) << "NvEnc: couldn't recreate the conversion context for " << img.width << 'x' << img.height;
        return -1;
      }
      const int *coefficients = sws_getCoefficients(matrix_coefficients(staged_colorspace.colorspace));
      sws_setColorspaceDetails(sws, coefficients, 1, coefficients, staged_colorspace.full_range ? 1 : 0, 0, 1 << 16, 1 << 16);
    }

    if (av_frame_make_writable(staging) < 0) {
      return -1;
    }

    const std::uint8_t *source_data[] = { img.data, nullptr, nullptr, nullptr };
    const int source_linesize[] = { img.row_pitch, 0, 0, 0 };
    if (sws_scale(sws, source_data, source_linesize, 0, img.height, staging->data, staging->linesize) != encoded_height) {
      BOOST_LOG(error) << "NvEnc: sws_scale() produced an unexpected number of rows";
      return -1;
    }

    if (!encoder->with_context([&] {
          const auto pitch = static_cast<std::size_t>(encoder->input_pitch());
          const auto height = static_cast<std::size_t>(encoded_height);
          const std::size_t row_bytes = plane_row_bytes(format, encoded_width);

          struct plane_t {
            const std::uint8_t *data;
            int linesize;
            std::size_t offset;
            std::size_t rows;
          };

          // NV12/P010 carry interleaved chroma after the luma plane; 4:4:4 stacks three planes.
          std::array<plane_t, 3> planes {};
          std::size_t plane_count = 0;
          if (format == platf::pix_fmt_e::nv12 || format == platf::pix_fmt_e::p010) {
            planes[0] = { staging->data[0], staging->linesize[0], 0, height };
            planes[1] = { staging->data[1], staging->linesize[1], pitch * height, height / 2 };
            plane_count = 2;
          }
          else {
            for (std::size_t plane = 0; plane < 3; ++plane) {
              planes[plane] = { staging->data[plane], staging->linesize[plane], pitch * height * plane, height };
            }
            plane_count = 3;
          }

          for (std::size_t plane = 0; plane < plane_count; ++plane) {
            if (!planes[plane].data) {
              continue;
            }
            if (!encoder->upload_host_plane(planes[plane].data, planes[plane].linesize, planes[plane].offset,
                  row_bytes, planes[plane].rows)) {
              return;
            }
          }
        })) {
      return -1;
    }
    return 0;
  }

  std::unique_ptr<platf::nvenc_encode_device_t>
  make_nvenc_device(platf::pix_fmt_e format) {
    return std::make_unique<nvenc_device_t>(format);
  }

}  // namespace nvenc
