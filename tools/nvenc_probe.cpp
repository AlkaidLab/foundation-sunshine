/**
 * @file tools/nvenc_probe.cpp
 * @brief Probe the host's NVENC SDK without depending on FFmpeg.
 *
 * The Linux port encodes through FFmpeg's nvenc wrapper, so the question "could
 * Sunshine drive the SDK directly?" has never been answered on real hardware.
 * This probe dlopen()s libnvidia-encode.so.1 and libcuda.so.1, creates a CUDA
 * context on the primary device, opens one NVENC session per codec and reports
 * what the driver advertises (bit depth, YUV 4:4:4, lookahead, async, ...).
 *
 * It is a spike tool, not part of the build: compile it by hand, as written in
 * LINUX_PORT_GAPS.md §14.4. Nothing here is linked into sunshine.
 *
 *   g++ -std=c++23 -O2 -I third-party/nvenc-headers/1301/include \
 *     tools/nvenc_probe.cpp -o /tmp/nvenc_probe -ldl
 */
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

#include <dlfcn.h>
#include <ffnvcodec/nvEncodeAPI.h>

namespace {
  template <typename T>
  T
  resolve(void *handle, const char *name) {
    auto fn = reinterpret_cast<T>(dlsym(handle, name));
    if (!fn) {
      std::fprintf(stderr, "missing symbol %s\n", name);
    }
    return fn;
  }

  // CUDA driver API, only what the session needs.
  using cuInit_t = int (*)(unsigned);
  using cuDeviceGet_t = int (*)(int *, int);
  using cuDevicePrimaryCtxRetain_t = int (*)(void **, int);
  using cuCtxPushCurrent_t = int (*)(void *);
  using cuCtxPopCurrent_t = int (*)(void **);
  using cuDevicePrimaryCtxRelease_t = int (*)(int);

  struct cuda_ctx_t {
    void *library {};
    cuDevicePrimaryCtxRetain_t retain {};
    cuCtxPushCurrent_t push {};
    cuCtxPopCurrent_t pop {};
    cuDevicePrimaryCtxRelease_t release {};
    void *context {};
    int device {};
  };

  bool
  open_cuda(cuda_ctx_t &cuda) {
    cuda.library = dlopen("libcuda.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!cuda.library) {
      std::fprintf(stderr, "libcuda.so.1: %s\n", dlerror());
      return false;
    }
    auto init = resolve<cuInit_t>(cuda.library, "cuInit");
    auto get_device = resolve<cuDeviceGet_t>(cuda.library, "cuDeviceGet");
    cuda.retain = resolve<cuDevicePrimaryCtxRetain_t>(cuda.library, "cuDevicePrimaryCtxRetain");
    cuda.push = resolve<cuCtxPushCurrent_t>(cuda.library, "cuCtxPushCurrent");
    cuda.pop = resolve<cuCtxPopCurrent_t>(cuda.library, "cuCtxPopCurrent");
    cuda.release = resolve<cuDevicePrimaryCtxRelease_t>(cuda.library, "cuDevicePrimaryCtxRelease");
    if (!init || !get_device || !cuda.retain || !cuda.push || !cuda.pop || !cuda.release) {
      return false;
    }

    if (init(0) != 0 || get_device(&cuda.device, 0) != 0) {
      std::fprintf(stderr, "no usable CUDA device\n");
      return false;
    }
    if (cuda.retain(&cuda.context, cuda.device) != 0) {
      std::fprintf(stderr, "cuDevicePrimaryCtxRetain failed\n");
      return false;
    }
    cuda.push(cuda.context);
    return true;
  }

  std::string_view
  codec_name(GUID guid) {
    if (std::memcmp(&guid, &NV_ENC_CODEC_H264_GUID, sizeof(GUID)) == 0) return "h264";
    if (std::memcmp(&guid, &NV_ENC_CODEC_HEVC_GUID, sizeof(GUID)) == 0) return "hevc";
    if (std::memcmp(&guid, &NV_ENC_CODEC_AV1_GUID, sizeof(GUID)) == 0) return "av1";
    return "unknown";
  }
}  // namespace

int
main() {
  void *nvenc = dlopen("libnvidia-encode.so.1", RTLD_NOW | RTLD_LOCAL);
  if (!nvenc) {
    std::fprintf(stderr, "libnvidia-encode.so.1: %s\n", dlerror());
    return 1;
  }

  auto get_version = resolve<decltype(&NvEncodeAPIGetMaxSupportedVersion)>(nvenc, "NvEncodeAPIGetMaxSupportedVersion");
  auto create = resolve<decltype(&NvEncodeAPICreateInstance)>(nvenc, "NvEncodeAPICreateInstance");
  if (!create) {
    return 1;
  }

  std::uint32_t driver_api = 0;
  if (get_version) {
    get_version(&driver_api);
  }
  std::printf("compiled_api=%u.%u driver_api=%u.%u\n",
              NVENCAPI_MAJOR_VERSION, NVENCAPI_MINOR_VERSION,
              driver_api >> 4, driver_api & 0xf);

  NV_ENCODE_API_FUNCTION_LIST functions {};
  functions.version = NV_ENCODE_API_FUNCTION_LIST_VER;
  if (create(&functions) != NV_ENC_SUCCESS) {
    std::fprintf(stderr, "NvEncodeAPICreateInstance failed\n");
    return 1;
  }

  cuda_ctx_t cuda;
  if (!open_cuda(cuda)) {
    return 1;
  }

  NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS params {};
  params.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
  params.deviceType = NV_ENC_DEVICE_TYPE_CUDA;
  params.device = cuda.context;
  params.apiVersion = NVENCAPI_VERSION;

  void *session = nullptr;
  if (functions.nvEncOpenEncodeSessionEx(&params, &session) != NV_ENC_SUCCESS || !session) {
    std::fprintf(stderr, "nvEncOpenEncodeSessionEx(cuda) failed\n");
    return 1;
  }

  const GUID codecs[] { NV_ENC_CODEC_H264_GUID, NV_ENC_CODEC_HEVC_GUID, NV_ENC_CODEC_AV1_GUID };
  for (const auto &codec : codecs) {
    GUID presets[64] {};
    std::uint32_t preset_count = 0;
    if (functions.nvEncGetEncodePresetGUIDs(session, codec, presets, 64, &preset_count) != NV_ENC_SUCCESS) {
      std::printf("%s: no presets (codec unsupported?)\n", std::string(codec_name(codec)).c_str());
      continue;
    }

    GUID profile_guids[64] {};
    std::uint32_t profile_count = 0;
    functions.nvEncGetEncodeProfileGUIDs(session, codec, profile_guids, 64, &profile_count);

    NV_ENC_CAPS_PARAM caps_param {};
    caps_param.version = NV_ENC_CAPS_PARAM_VER;
    caps_param.capsToQuery = NV_ENC_CAPS_SUPPORT_YUV444_ENCODE;
    int yuv444 = 0;
    functions.nvEncGetEncodeCaps(session, codec, &caps_param, &yuv444);

    caps_param.capsToQuery = NV_ENC_CAPS_SUPPORT_LOOKAHEAD;
    int lookahead = 0;
    functions.nvEncGetEncodeCaps(session, codec, &caps_param, &lookahead);

    caps_param.capsToQuery = NV_ENC_CAPS_SUPPORT_MULTIPLE_REF_FRAMES;
    int multi_ref = 0;
    functions.nvEncGetEncodeCaps(session, codec, &caps_param, &multi_ref);

    caps_param.capsToQuery = NV_ENC_CAPS_SUPPORT_10BIT_ENCODE;
    int ten_bit = 0;
    functions.nvEncGetEncodeCaps(session, codec, &caps_param, &ten_bit);

    std::printf("%s: presets=%u profiles=%u yuv444=%d lookahead=%d multi_ref=%d 10bit=%d\n",
                std::string(codec_name(codec)).c_str(), preset_count, profile_count, yuv444, lookahead, multi_ref, ten_bit);
  }

  functions.nvEncDestroyEncoder(session);
  void *popped = nullptr;
  cuda.pop(&popped);
  cuda.release(cuda.device);
  return 0;
}
