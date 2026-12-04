/**
 * @file src/nvenc/linux/nvenc_device.h
 * @brief Declarations for the Linux platform encode device feeding the native NVENC encoder.
 *
 * The Windows encoder gets its frames from D3D11 surfaces. Linux captures into host memory in most
 * configurations (KMS, X11, Wayland portal), so the device converts the captured image with libswscale
 * and uploads the planes into the encoder's registered CUDA surface. Windows' CUDA-interop path
 * instead hands over device memory; that needs the CUDA capture backend and is not wired yet.
 */
#pragma once

#include "../../platform/common.h"
#include "../nvenc_encoder.h"
#include "nvenc_cuda.h"

#include <memory>

struct SwsContext;
struct AVFrame;

namespace nvenc {

  /**
   * @brief Host-memory encode device for `nvenc_cuda`.
   */
  class nvenc_device_t: public platf::nvenc_encode_device_t {
  public:
    explicit nvenc_device_t(platf::pix_fmt_e format);
    ~nvenc_device_t() override;

    bool
    init_encoder(const ::video::config_t &client_config, const ::video::sunshine_colorspace_t &colorspace, bool is_probe = false) override;

    int
    convert(platf::img_t &img) override;

  private:
    bool
    prepare_conversion(int width, int height, const ::video::sunshine_colorspace_t &colorspace);

    /// Host pixel format of a captured image, or AV_PIX_FMT_NONE when it is not host-visible.
    static AVPixelFormat
    source_pixel_format(const platf::img_t &img);

    platf::pix_fmt_e format;
    std::unique_ptr<nvenc_cuda> encoder;
    SwsContext *sws = nullptr;
    AVFrame *staging = nullptr;
    AVPixelFormat staging_format = AV_PIX_FMT_NONE;
    ::video::sunshine_colorspace_t staged_colorspace {};
    int encoded_width = 0;
    int encoded_height = 0;
  };

  /**
   * @brief Create the Linux platform encode device for a negotiated pixel format.
   * @return `nullptr` for formats the CUDA-linear path does not carry.
   */
  std::unique_ptr<platf::nvenc_encode_device_t>
  make_nvenc_device(platf::pix_fmt_e format);

}  // namespace nvenc
