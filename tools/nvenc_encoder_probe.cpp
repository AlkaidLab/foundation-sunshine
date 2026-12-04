/**
 * @file tools/nvenc_encoder_probe.cpp
 * @brief Headless check of the Linux native NVENC encoder (`nvenc::nvenc_cuda`).
 *
 * Creates an encoder through the production class, fills its registered CUDA surface with gradient
 * luma, encodes a few frames, changes the bitrate and invalidates reference frames. It is registered
 * as the ctest case `nvenc_encoder_integration`; on a machine without the NVIDIA driver (or without
 * NVENC-capable hardware) it reports the reason and exits 0, like the other hardware probes.
 *
 * The `NVENC_PROBE_COLOR_DUMP` / `NVENC_PROBE_COLOR_RESIZE_DUMP` / `NVENC_PROBE_HDR_DUMP` /
 * `NVENC_PROBE_COLOR_601_DUMP` / `NVENC_PROBE_COLOR_444_DUMP` / `NVENC_PROBE_HLG_DUMP` /
 * `NVENC_PROBE_DYN_HDR_DUMP` / `NVENC_PROBE_DV_DUMP` environment variables dump colour, HDR and
 * Dolby Vision streams for
 * `tools/test-nvenc-color.sh`, which decodes them and asserts the colour maths and VUI.
 */
#include "src/nvenc/linux/nvenc_cuda.h"
#include "src/video_dolby_vision.h"
#include "src/nvenc/linux/nvenc_device.h"

#include <vector>

extern "C" {
  #include <libavutil/hwcontext.h>
  #include <libavutil/hwcontext_cuda.h>
  #include <libavutil/imgutils.h>
}

#include <dlfcn.h>

#include <cstdio>
#include <cstdlib>

namespace {

  using cu_memset_d8_v2_fn = CUresult (*)(CUdeviceptr, unsigned char, size_t);
  using cu_memcpy2d_v2_fn = CUresult (*)(const CUDA_MEMCPY2D *);
  using cu_init_fn = CUresult (*)(unsigned int);
  using cu_device_get_fn = CUresult (*)(int *, int);
  using cu_ctx_create_fn = CUresult (*)(CUcontext *, unsigned int, int);
  using cu_ctx_destroy_fn = CUresult (*)(CUcontext);

  struct cuda_copy_api_t {
    void *library = nullptr;
    cu_memset_d8_v2_fn memset_d8 = nullptr;
    cu_memcpy2d_v2_fn memcpy2d = nullptr;
    cu_init_fn init = nullptr;
    cu_device_get_fn device_get = nullptr;
    cu_ctx_create_fn ctx_create = nullptr;
    cu_ctx_destroy_fn ctx_destroy = nullptr;

    bool
    load() {
      library = dlopen("libcuda.so.1", RTLD_NOW | RTLD_LOCAL);
      if (!library) {
        library = dlopen("libcuda.so", RTLD_NOW | RTLD_LOCAL);
      }
      if (!library) {
        return false;
      }
      memset_d8 = reinterpret_cast<cu_memset_d8_v2_fn>(dlsym(library, "cuMemsetD8_v2"));
      memcpy2d = reinterpret_cast<cu_memcpy2d_v2_fn>(dlsym(library, "cuMemcpy2D_v2"));
      init = reinterpret_cast<cu_init_fn>(dlsym(library, "cuInit"));
      device_get = reinterpret_cast<cu_device_get_fn>(dlsym(library, "cuDeviceGet"));
      ctx_create = reinterpret_cast<cu_ctx_create_fn>(dlsym(library, "cuCtxCreate_v2"));
      ctx_destroy = reinterpret_cast<cu_ctx_destroy_fn>(dlsym(library, "cuCtxDestroy_v2"));
      return memset_d8 && memcpy2d && init && device_get && ctx_create && ctx_destroy;
    }

    ~cuda_copy_api_t() {
      if (library) {
        dlclose(library);
      }
    }
  };

  /** Fill the NV12 surface: luma gradient, neutral chroma. */
  bool
  fill_nv12(nvenc::nvenc_cuda &encoder, cuda_copy_api_t &copy, int frame_index) {
    auto surface = encoder.input_surface();
    auto pitch = static_cast<size_t>(encoder.input_pitch());
    auto width = static_cast<size_t>(encoder.input_row_bytes());
    auto height = static_cast<size_t>(encoder.input_rows()) * 2 / 3;

    bool ok = true;
    encoder.with_context([&] {
      for (size_t row = 0; row < height; ++row) {
        auto value = static_cast<unsigned char>((row + frame_index * 8) & 0xff);
        ok = ok && copy.memset_d8(surface + row * pitch, value, width) == CUDA_SUCCESS;
      }
      // UV plane: 128 is neutral chroma in limited range video.
      ok = ok && copy.memset_d8(surface + pitch * height, 128, pitch * (height / 2)) == CUDA_SUCCESS;
    });
    return ok;
  }

}  // namespace

int
main() {
  nvenc::nvenc_cuda encoder;
  cuda_copy_api_t copy;
  if (!copy.load()) {
    std::printf("nvenc probe: libcuda.so is not available, skipping\n");
    return 0;
  }

  video::config_t client_config {};
  client_config.width = 640;
  client_config.height = 480;
  client_config.framerate = 60;
  client_config.bitrate = 4000;
  client_config.videoFormat = 0;  // H.264
  client_config.chromaSamplingType = 0;
  client_config.numRefFrames = 1;
  client_config.slicesPerFrame = 1;

  video::sunshine_colorspace_t colorspace { video::colorspace_e::rec709, true, 8 };
  nvenc::nvenc_config config;

  if (!encoder.create_encoder(config, client_config, colorspace, platf::pix_fmt_e::nv12, true)) {
    std::printf("nvenc probe: no NVENC session on this machine, skipping\n");
    return 0;
  }

  std::printf("nvenc probe: surface pitch=%u rows=%u\n", encoder.input_pitch(), encoder.input_rows());

  size_t encoded_frames = 0;
  size_t last_size = 0;
  for (int frame = 0; frame < 4; ++frame) {
    if (!fill_nv12(encoder, copy, frame)) {
      std::printf("nvenc probe: failed to fill the input surface\n");
      encoder.destroy_encoder();
      return 1;
    }
    auto encoded = encoder.encode_frame(static_cast<uint64_t>(frame), frame == 0);
    if (encoded.data.empty()) {
      std::printf("nvenc probe: frame %d produced no bitstream\n", frame);
      encoder.destroy_encoder();
      return 1;
    }
    last_size = encoded.data.size();
    ++encoded_frames;
    std::printf("nvenc probe: frame %d -> %zu bytes\n", frame, last_size);
  }

  if (!encoder.set_bitrate(2000)) {
    std::printf("nvenc probe: set_bitrate() failed\n");
    encoder.destroy_encoder();
    return 1;
  }
  std::printf("nvenc probe: bitrate changed to 2000 kbps\n");

  if (!encoder.invalidate_ref_frames(1, 2)) {
    // The driver can refuse a range that reaches frames it has already dropped; the documented
    // contract then asks the caller for a forced IDR, which is what the next frame does.
    std::printf("nvenc probe: RFI range refused, recovering with a forced IDR\n");
    if (!fill_nv12(encoder, copy, 4)) {
      std::printf("nvenc probe: failed to fill the input surface\n");
      encoder.destroy_encoder();
      return 1;
    }
    auto encoded = encoder.encode_frame(4, true);
    if (encoded.data.empty()) {
      std::printf("nvenc probe: forced-IDR frame produced no bitstream\n");
      encoder.destroy_encoder();
      return 1;
    }
    std::printf("nvenc probe: forced IDR -> %zu bytes\n", encoded.data.size());
  }
  else {
    std::printf("nvenc probe: reference frames invalidated\n");
  }

  encoder.destroy_encoder();
  std::printf("nvenc probe: ok, %zu frames encoded, last %zu bytes\n", encoded_frames, last_size);

  // A caller-owned context must outlive the encoder: the destructor pushes it again to free the
  // surface, so destroying the context first corrupts the heap. With that ordering it is usable.
  // This is what a CUDA capture backend needs: the encoder shares the capture context.
  if (copy.init(0) == CUDA_SUCCESS) {
    int device = 0;
    CUcontext external = nullptr;
    if (copy.device_get(&device, 0) == CUDA_SUCCESS && copy.ctx_create(&external, 0, device) == CUDA_SUCCESS) {
      {
        nvenc::nvenc_cuda detached;
        detached.use_external_context(external);
        video::config_t cfg {};
        cfg.width = 640; cfg.height = 480; cfg.framerate = 60; cfg.bitrate = 4000;
        // H.264 on this GPU has no 10-bit 4:2:0 support, so the 10-bit case goes through HEVC.
    cfg.videoFormat = 0;
        video::sunshine_colorspace_t cs { video::colorspace_e::rec709, true, 8 };
        nvenc::nvenc_config ncfg;
        bool ok = detached.create_encoder(ncfg, cfg, cs, platf::pix_fmt_e::nv12, true);
        std::printf("nvenc probe: external own context create=%d\n", ok);
        detached.destroy_encoder();
      }
      copy.ctx_destroy(external);
      std::printf("nvenc probe: external context destroyed after the encoder\n");
    }
  }
  // The same with an FFmpeg hwframe pool's context, which is where Linux capture frames live:
  // encode on the context that owns the pool, then release the pool after the encoder is gone.
  {
    AVBufferRef *device = nullptr;
    if (av_hwdevice_ctx_create(&device, AV_HWDEVICE_TYPE_CUDA, nullptr, nullptr, 0) == 0) {
      auto *hw_device = reinterpret_cast<AVHWDeviceContext*>(device->data);
      auto *cuda_device = reinterpret_cast<AVCUDADeviceContext*>(hw_device->hwctx);
      CUcontext ffmpeg_context = cuda_device->cuda_ctx;
      std::printf("nvenc probe: ffmpeg cuda context=%p\n", static_cast<void*>(ffmpeg_context));

      AVBufferRef *frames = nullptr;
      if (ffmpeg_context && (frames = av_hwframe_ctx_alloc(device))) {
        auto *hw_frames = reinterpret_cast<AVHWFramesContext*>(frames->data);
        hw_frames->format = AV_PIX_FMT_CUDA;
        hw_frames->sw_format = AV_PIX_FMT_NV12;
        hw_frames->width = 640;
        hw_frames->height = 480;
        if (av_hwframe_ctx_init(frames) == 0) {
          AVFrame *sw_frame = av_frame_alloc();
          AVFrame *hw_frame = av_frame_alloc();
          if (sw_frame && hw_frame && av_hwframe_get_buffer(frames, hw_frame, 0) == 0) {
            sw_frame->format = AV_PIX_FMT_NV12;
            sw_frame->width = 640;
            sw_frame->height = 480;
            if (av_frame_get_buffer(sw_frame, 0) == 0) {
              for (int y = 0; y < 480; ++y) {
                std::memset(sw_frame->data[0] + y * sw_frame->linesize[0], (y * 3) & 0xff, 640);
              }
              std::memset(sw_frame->data[1], 128, sw_frame->linesize[1] * 240);

              if (av_hwframe_transfer_data(hw_frame, sw_frame, 0) == 0) {
                {
                  nvenc::nvenc_cuda detached;
                  detached.use_external_context(ffmpeg_context);
                  video::config_t cfg {};
                  cfg.width = 640; cfg.height = 480; cfg.framerate = 60; cfg.bitrate = 4000;
                  // H.264 on this GPU has no 10-bit 4:2:0 support, so the 10-bit case goes through HEVC.
    cfg.videoFormat = 0;
                  video::sunshine_colorspace_t cs { video::colorspace_e::rec709, true, 8 };
                  nvenc::nvenc_config ncfg;
                  bool ok = detached.create_encoder(ncfg, cfg, cs, platf::pix_fmt_e::nv12, true);
                  std::printf("nvenc probe: ffmpeg context create=%d pitch=%u rows=%u\n", ok, detached.input_pitch(), detached.input_rows());
                  detached.destroy_encoder();
                }
                std::printf("nvenc probe: ffmpeg context experiment done\n");
              }
            }
          }
          av_frame_free(&sw_frame);
          av_frame_free(&hw_frame);
        }
        av_buffer_unref(&frames);
      }
      av_buffer_unref(&device);
    }
  }

  // The Linux platform encode device: a host BGRA frame goes through sws into the registered
  // CUDA surface and then through the encoder. This is what `video.cpp` will call per frame.
  struct probe_img_t: platf::img_t {};
  auto check_device = [&](platf::pix_fmt_e format, const video::sunshine_colorspace_t &cs, bool ten_bit) -> bool {
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(640) * 480 * 4);
    for (std::size_t i = 0; i < pixels.size(); i += 4) {
      pixels[i + 0] = static_cast<std::uint8_t>((i / 4) & 0xff);
      pixels[i + 1] = static_cast<std::uint8_t>(((i / 4) / 640 * 5) & 0xff);
      pixels[i + 2] = 0x40;
      pixels[i + 3] = 0xff;
    }
    probe_img_t image;
    image.data = pixels.data();
    image.width = 640;
    image.height = 480;
    image.pixel_pitch = 4;
    image.row_pitch = 640 * 4;

    nvenc::nvenc_device_t device(format);
    video::config_t cfg {};
    cfg.width = 640; cfg.height = 480; cfg.framerate = 60; cfg.bitrate = 4000;
    // H.264 on this GPU has no 10-bit 4:2:0 support, so the 10-bit case goes through HEVC.
    cfg.videoFormat = ten_bit ? 1 : 0;
    cfg.chromaSamplingType = ten_bit ? 2 : 0;
    cfg.numRefFrames = 1; cfg.slicesPerFrame = 1;
    if (!device.init_encoder(cfg, cs, true)) {
      std::printf("nvenc probe: device(%s) encoder init failed\n", ten_bit ? "p010" : "nv12");
      return false;
    }
    if (device.convert(image) < 0) {
      std::printf("nvenc probe: device(%s) convert failed\n", ten_bit ? "p010" : "nv12");
      return false;
    }
    auto encoded = device.nvenc->encode_frame(0, true);
    std::printf("nvenc probe: device(%s) -> %zu bytes\n", ten_bit ? "p010" : "nv12", encoded.data.size());
    if (encoded.data.empty()) {
      return false;
    }
    auto again = device.nvenc->encode_frame(1, false);
    std::printf("nvenc probe: device(%s) frame 2 -> %zu bytes\n", ten_bit ? "p010" : "nv12", again.data.size());
    return !again.data.empty();
  };

  // Colour round trip: a known BGRA pattern must come back as Rec.709 limited-range video. The
  // optional resize dump feeds a larger image so the swscale rebuild branch is exercised too.
  auto run_color_dump = [&](int image_width, int image_height, const char *dump_path,
    video::sunshine_colorspace_t color_colorspace = { video::colorspace_e::rec709, false, 8 },
    platf::pix_fmt_e pix_fmt = platf::pix_fmt_e::nv12,
    int video_format = 0) -> bool {
    const int color_width = 640;
    const int color_height = 480;
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(image_width) * image_height * 4);
    auto paint = [&](int x0, int y0, int x1, int y1, std::uint8_t red, std::uint8_t green, std::uint8_t blue) {
      for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
          auto *pixel = &pixels[(static_cast<std::size_t>(y) * image_width + x) * 4];
          pixel[0] = blue;
          pixel[1] = green;
          pixel[2] = red;
          pixel[3] = 0xff;
        }
      }
    };
    paint(0, 0, image_width / 2, image_height / 2, 255, 255, 255);
    paint(image_width / 2, 0, image_width, image_height / 2, 255, 0, 0);
    paint(0, image_height / 2, image_width / 2, image_height, 0, 255, 0);
    paint(image_width / 2, image_height / 2, image_width, image_height, 0, 0, 255);

    probe_img_t color_image;
    color_image.data = pixels.data();
    color_image.width = image_width;
    color_image.height = image_height;
    color_image.pixel_pitch = 4;
    color_image.row_pitch = image_width * 4;

    nvenc::nvenc_device_t color_device(pix_fmt);
    video::config_t color_config {};
    color_config.width = color_width;
    color_config.height = color_height;
    color_config.framerate = 60;
    color_config.bitrate = 8000;
    color_config.videoFormat = video_format;
    color_config.chromaSamplingType = pix_fmt == platf::pix_fmt_e::yuv444p16 ? 3 : 2;
    color_config.numRefFrames = 1;
    color_config.slicesPerFrame = 1;
    if (!color_device.init_encoder(color_config, color_colorspace, true) || color_device.convert(color_image) < 0) {
      std::printf("nvenc probe: color round trip setup failed\n");
      return false;
    }
    auto packet = color_device.nvenc->encode_frame(0, true);
    if (packet.data.empty()) {
      std::printf("nvenc probe: color round trip encode failed\n");
      return false;
    }
    std::FILE *file = std::fopen(dump_path, "wb");
    if (!file) {
      std::printf("nvenc probe: cannot write the color dump to %s\n", dump_path);
      return false;
    }
    std::fwrite(packet.data.data(), 1, packet.data.size(), file);
    std::fclose(file);
    std::printf("nvenc probe: color dump %zu bytes -> %s\n", packet.data.size(), dump_path);
    return true;
  };

  if (const char *dump_path = std::getenv("NVENC_PROBE_COLOR_DUMP")) {
    if (!run_color_dump(640, 480, dump_path)) {
      return 1;
    }
  }
  if (const char *dump_path = std::getenv("NVENC_PROBE_COLOR_RESIZE_DUMP")) {
    if (!run_color_dump(1280, 720, dump_path)) {
      return 1;
    }
  }
  if (const char *dump_path = std::getenv("NVENC_PROBE_COLOR_601_DUMP")) {
    if (!run_color_dump(640, 480, dump_path, { video::colorspace_e::rec601, true, 8 })) {
      return 1;
    }
  }
  if (const char *dump_path = std::getenv("NVENC_PROBE_COLOR_444_DUMP")) {
    if (!run_color_dump(640, 480, dump_path, { video::colorspace_e::rec709, false, 10 }, platf::pix_fmt_e::yuv444p16, 1)) {
      return 1;
    }
  }

  // HDR signalling: a P010/HEVC stream must carry the VUI its colourspace implies.
  auto run_hdr_dump = [&](video::colorspace_e colorspace, const char *dump_path, bool inject_dv = false) -> bool {
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(640) * 480 * 4);
    for (std::size_t i = 0; i < pixels.size(); i += 4) {
      pixels[i + 0] = 0x00;
      pixels[i + 1] = 0x00;
      pixels[i + 2] = 0x80;
      pixels[i + 3] = 0xff;
    }
    probe_img_t hdr_image;
    hdr_image.data = pixels.data();
    hdr_image.width = 640;
    hdr_image.height = 480;
    hdr_image.pixel_pitch = 4;
    hdr_image.row_pitch = 640 * 4;

    nvenc::nvenc_device_t hdr_device(platf::pix_fmt_e::p010);
    video::config_t hdr_config {};
    hdr_config.width = 640;
    hdr_config.height = 480;
    hdr_config.framerate = 60;
    hdr_config.bitrate = 8000;
    hdr_config.videoFormat = 1;
    hdr_config.chromaSamplingType = 2;
    hdr_config.numRefFrames = 1;
    hdr_config.slicesPerFrame = 1;
    const video::sunshine_colorspace_t hdr_colorspace { colorspace, false, 10 };
    if (!hdr_device.init_encoder(hdr_config, hdr_colorspace, true) || hdr_device.convert(hdr_image) < 0) {
      std::printf("nvenc probe: HDR dump setup failed\n");
      return false;
    }
    auto packet = hdr_device.nvenc->encode_frame(0, true);
    if (packet.data.empty()) {
      std::printf("nvenc probe: HDR dump encode failed\n");
      return false;
    }

    if (inject_dv) {
      // Same path video.cpp takes for a Dolby Vision session: the shared injector splices an
      // UNSPEC 62 NAL into the access unit our native NVENC path produced.
      video::dolby_vision::rpu_injector_t injector;
      if (!injector.configure(video::dolby_vision::session_config_t { 1000, 1, 0, 0 })) {
        std::printf("nvenc probe: Dolby Vision injector refused the config\n");
        return false;
      }
      platf::hdr_frame_luminance_stats_t stats {};
      stats.valid = true;
      stats.max_maxrgb = 900;
      stats.avg_maxrgb = 120;
      stats.avg_maxrgb_pq = 0.55f;
      stats.percentile_1_pq = 0.35f;
      stats.percentile_10_pq = 0.45f;
      stats.percentile_90_pq = 0.72f;
      stats.percentile_99 = 700;
      stats.distribution_maxrgb[0] = 12;
      stats.distribution_maxrgb[8] = 900;
      stats.analysis_max_nits = 10000;
      injector.prepare_frame(stats, std::chrono::steady_clock::now());
      injector.stage(0, stats);
      const auto before = packet.data.size();
      if (!injector.inject(0, packet.data)) {
        std::printf("nvenc probe: Dolby Vision RPU was refused\n");
        return false;
      }
      std::printf("nvenc probe: Dolby Vision RPU +%zu bytes\n", packet.data.size() - before);
    }
    std::FILE *file = std::fopen(dump_path, "wb");
    if (!file) {
      std::printf("nvenc probe: cannot write the HDR dump to %s\n", dump_path);
      return false;
    }
    std::fwrite(packet.data.data(), 1, packet.data.size(), file);
    std::fclose(file);
    std::printf("nvenc probe: HDR dump (%s) %zu bytes -> %s\n",
      colorspace == video::colorspace_e::bt2020hlg ? "hlg" : "pq", packet.data.size(), dump_path);
    return true;
  };

  if (const char *dump_path = std::getenv("NVENC_PROBE_HDR_DUMP")) {
    if (!run_hdr_dump(video::colorspace_e::bt2020, dump_path)) {
      return 1;
    }
  }
  if (const char *dump_path = std::getenv("NVENC_PROBE_DV_DUMP")) {
    if (!run_hdr_dump(video::colorspace_e::bt2020, dump_path, true)) {
      return 1;
    }
  }
  if (const char *dump_path = std::getenv("NVENC_PROBE_HLG_DUMP")) {
    if (!run_hdr_dump(video::colorspace_e::bt2020hlg, dump_path)) {
      return 1;
    }
  }

  // Dynamic metadata (HDR10+ / HDR Vivid) is injected from the analyzer's luminance stats, so a
  // frame encoded with valid stats must carry an ITU-T T.35 SEI next to the static mastering SEI.
  if (const char *dump_path = std::getenv("NVENC_PROBE_DYN_HDR_DUMP")) {
    nvenc::nvenc_device_t dyn_device(platf::pix_fmt_e::p010);
    video::config_t dyn_config {};
    dyn_config.width = 640;
    dyn_config.height = 480;
    dyn_config.framerate = 60;
    dyn_config.bitrate = 8000;
    dyn_config.videoFormat = 1;
    dyn_config.chromaSamplingType = 2;
    dyn_config.numRefFrames = 1;
    dyn_config.slicesPerFrame = 1;
    const video::sunshine_colorspace_t dyn_colorspace { video::colorspace_e::bt2020, false, 10 };
    if (!dyn_device.init_encoder(dyn_config, dyn_colorspace, true)) {
      std::printf("nvenc probe: dynamic HDR setup failed\n");
      return 1;
    }

    nvenc::nvenc_hdr_metadata meta {};
    meta.displayPrimaries[0] = { 35400, 14600 };  // BT.2020 R
    meta.displayPrimaries[1] = { 8500, 39850 };   // G
    meta.displayPrimaries[2] = { 6550, 2300 };    // B
    meta.whitePoint = { 15635, 16450 };
    meta.maxDisplayLuminance = 1000;
    meta.minDisplayLuminance = 50;
    meta.targetDisplayLuminance = 400;
    meta.maxContentLightLevel = 1000;
    meta.maxFrameAverageLightLevel = 300;
    dyn_device.nvenc->set_hdr_metadata(meta);

    platf::hdr_frame_luminance_stats_t stats {};
    stats.min_maxrgb = 0.0f;
    stats.max_maxrgb = 900.0f;
    stats.avg_maxrgb = 120.0f;
    stats.avg_maxrgb_pq = 0.55f;
    stats.percentile_1_pq = 0.35f;
    stats.near_black_fraction = 0.0f;
    stats.near_black_stats_valid = true;
    stats.percentile_10_pq = 0.45f;
    stats.percentile_90_pq = 0.72f;
    stats.percentile_99 = 700.0f;
    for (std::size_t i = 0; i < platf::hdr_frame_luminance_stats_t::HDR10PLUS_PERCENTILES; ++i) {
      stats.distribution_maxrgb[i] = 40.0f + static_cast<float>(i) * 90.0f;
    }
    stats.analysis_max_nits = 10000.0f;
    stats.valid = true;
    dyn_device.nvenc->set_luminance_stats(stats);

    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(640) * 480 * 4);
    for (std::size_t i = 0; i < pixels.size(); i += 4) {
      pixels[i + 0] = 0x00;
      pixels[i + 1] = 0x00;
      pixels[i + 2] = 0x80;
      pixels[i + 3] = 0xff;
    }
    probe_img_t dyn_image;
    dyn_image.data = pixels.data();
    dyn_image.width = 640;
    dyn_image.height = 480;
    dyn_image.pixel_pitch = 4;
    dyn_image.row_pitch = 640 * 4;
    if (dyn_device.convert(dyn_image) < 0) {
      std::printf("nvenc probe: dynamic HDR convert failed\n");
      return 1;
    }
    auto packet = dyn_device.nvenc->encode_frame(0, true);
    if (packet.data.empty()) {
      std::printf("nvenc probe: dynamic HDR encode failed\n");
      return 1;
    }
    std::FILE *file = std::fopen(dump_path, "wb");
    if (!file) {
      std::printf("nvenc probe: cannot write the dynamic HDR dump to %s\n", dump_path);
      return 1;
    }
    std::fwrite(packet.data.data(), 1, packet.data.size(), file);
    std::fclose(file);
    std::printf("nvenc probe: dynamic HDR dump %zu bytes -> %s\n", packet.data.size(), dump_path);
  }

  bool device_ok = check_device(platf::pix_fmt_e::nv12, { video::colorspace_e::rec709, false, 8 }, false);
  device_ok = device_ok && check_device(platf::pix_fmt_e::p010, { video::colorspace_e::bt2020, false, 10 }, true);
  std::printf("nvenc probe: platform device ok=%d\n", device_ok ? 1 : 0);

  return device_ok ? 0 : 1;
}
