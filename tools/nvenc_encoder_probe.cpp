/**
 * @file tools/nvenc_encoder_probe.cpp
 * @brief Headless check of the Linux native NVENC encoder (`nvenc::nvenc_cuda`).
 *
 * Creates an encoder through the production class, fills its registered CUDA surface with gradient
 * luma, encodes a few frames, changes the bitrate and invalidates reference frames. It is registered
 * as the ctest case `nvenc_encoder_integration`; on a machine without the NVIDIA driver (or without
 * NVENC-capable hardware) it reports the reason and exits 0, like the other hardware probes.
 */
#include "src/nvenc/linux/nvenc_cuda.h"

#include <dlfcn.h>

#include <cstdio>

namespace {

  using cu_memset_d8_v2_fn = CUresult (*)(CUdeviceptr, unsigned char, size_t);
  using cu_memcpy2d_v2_fn = CUresult (*)(const CUDA_MEMCPY2D *);

  struct cuda_copy_api_t {
    void *library = nullptr;
    cu_memset_d8_v2_fn memset_d8 = nullptr;
    cu_memcpy2d_v2_fn memcpy2d = nullptr;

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
      return memset_d8 && memcpy2d;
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
  return 0;
}
