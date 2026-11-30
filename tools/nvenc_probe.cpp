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
 * Besides the capability report it encodes one 640x480 NV12 frame out of CUDA memory and prints
 * the packet size, which is the interop a Linux NVENC port depends on. Two traps cost a round
 * each: `NV_ENC_INITIALIZE_PARAMS::tuningInfo` must match the tuning used for
 * `nvEncGetEncodePresetConfigEx` (otherwise INVALID_PARAM), and `NV_ENC_PIC_PARAMS::pictureStruct`
 * must be `NV_ENC_PIC_STRUCT_FRAME` (zero is not a valid value, also INVALID_PARAM).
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
  using cuMemAlloc_t = int (*)(void **, std::size_t);
  using cuMemFree_t = int (*)(void *);
  using cuMemsetD8_t = int (*)(void *, unsigned char, std::size_t);

  struct cuda_ctx_t {
    void *library {};
    cuDevicePrimaryCtxRetain_t retain {};
    cuCtxPushCurrent_t push {};
    cuCtxPopCurrent_t pop {};
    cuDevicePrimaryCtxRelease_t release {};
    cuMemAlloc_t mem_alloc {};
    cuMemFree_t mem_free {};
    cuMemsetD8_t memset_d8 {};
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
    cuda.mem_alloc = resolve<cuMemAlloc_t>(cuda.library, "cuMemAlloc_v2");
    cuda.mem_free = resolve<cuMemFree_t>(cuda.library, "cuMemFree_v2");
    cuda.memset_d8 = resolve<cuMemsetD8_t>(cuda.library, "cuMemsetD8_v2");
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


namespace {

  // Encode one black NV12 frame out of CUDA memory: the path a Linux NVENC port has to prove
  // (CUDA device pointer -> registered resource -> packets) before any of it is worth porting.
  void
  encode_smoke_test(NV_ENCODE_API_FUNCTION_LIST &functions, cuda_ctx_t &cuda, void *session) {
    constexpr std::uint32_t width = 640;
    constexpr std::uint32_t height = 480;
    const std::uint32_t pitch = 1024;  // NVENC wants an aligned pitch; 1024 is a multiple of 256

    NV_ENC_PRESET_CONFIG preset {};
    preset.version = NV_ENC_PRESET_CONFIG_VER;
    preset.presetCfg.version = NV_ENC_CONFIG_VER;
    const NV_ENC_TUNING_INFO tunings[] {
      NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY, NV_ENC_TUNING_INFO_LOW_LATENCY, NV_ENC_TUNING_INFO_HIGH_QUALITY,
    };
    bool got_preset = false;
    NV_ENC_TUNING_INFO tuning = NV_ENC_TUNING_INFO_UNDEFINED;
    for (const auto candidate : tunings) {
      if (functions.nvEncGetEncodePresetConfigEx(session, NV_ENC_CODEC_H264_GUID, NV_ENC_PRESET_P3_GUID, candidate, &preset) == NV_ENC_SUCCESS) {
        std::printf("encode: preset tuning=%d\n", static_cast<int>(candidate));
        tuning = candidate;
        got_preset = true;
        break;
      }
    }
    if (!got_preset) {
      std::printf("encode: no profile configuration\n");
      return;
    }

    NV_ENC_CONFIG config = preset.presetCfg;
    config.profileGUID = NV_ENC_H264_PROFILE_HIGH_GUID;
    config.gopLength = 30;
    config.frameIntervalP = 1;
    config.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CBR;
    config.rcParams.averageBitRate = 4000000;
    config.rcParams.maxBitRate = 4000000;

    NV_ENC_INITIALIZE_PARAMS init {};
    init.version = NV_ENC_INITIALIZE_PARAMS_VER;
    init.encodeGUID = NV_ENC_CODEC_H264_GUID;
    init.presetGUID = NV_ENC_PRESET_P3_GUID;
    init.encodeWidth = width;
    init.encodeHeight = height;
    init.maxEncodeWidth = width;
    init.maxEncodeHeight = height;
    init.darWidth = width;
    init.darHeight = height;
    init.frameRateNum = 60;
    init.frameRateDen = 1;
    init.enableEncodeAsync = 0;
    init.enablePTD = 1;
    init.bufferFormat = NV_ENC_BUFFER_FORMAT_NV12;
    // The driver rejects the session with NV_ENC_ERR_INVALID_PARAM unless tuningInfo matches the
    // tuning the preset configuration was fetched with.
    init.tuningInfo = tuning;
    init.encodeConfig = &config;

    const auto init_status = functions.nvEncInitializeEncoder(session, &init);
    if (init_status != NV_ENC_SUCCESS) {
      std::printf("encode: nvEncInitializeEncoder failed (0x%x)\n", static_cast<unsigned>(init_status));
      return;
    }

    void *device_ptr = nullptr;
    const std::size_t frame_bytes = static_cast<std::size_t>(pitch) * height * 3 / 2;
    if (cuda.mem_alloc(&device_ptr, frame_bytes) != 0 || !device_ptr) {
      std::printf("encode: cuMemAlloc failed\n");
      return;
    }
    cuda.memset_d8(device_ptr, 16, static_cast<std::size_t>(pitch) * height);                 // Y
    cuda.memset_d8(static_cast<std::uint8_t *>(device_ptr) + static_cast<std::size_t>(pitch) * height, 128,
                   static_cast<std::size_t>(pitch) * height / 2);                             // UV

    NV_ENC_REGISTER_RESOURCE registered {};
    registered.version = NV_ENC_REGISTER_RESOURCE_VER;
    registered.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_CUDADEVICEPTR;
    registered.width = width;
    registered.height = height;
    registered.pitch = pitch;
    registered.bufferFormat = NV_ENC_BUFFER_FORMAT_NV12;
    registered.resourceToRegister = device_ptr;
    if (functions.nvEncRegisterResource(session, &registered) != NV_ENC_SUCCESS) {
      std::printf("encode: nvEncRegisterResource failed\n");
      cuda.mem_free(device_ptr);
      return;
    }

    NV_ENC_MAP_INPUT_RESOURCE mapped {};
    mapped.version = NV_ENC_MAP_INPUT_RESOURCE_VER;
    mapped.registeredResource = registered.registeredResource;
    if (functions.nvEncMapInputResource(session, &mapped) != NV_ENC_SUCCESS) {
      std::printf("encode: nvEncMapInputResource failed\n");
      functions.nvEncUnregisterResource(session, registered.registeredResource);
      cuda.mem_free(device_ptr);
      return;
    }


    NV_ENC_CREATE_BITSTREAM_BUFFER bitstream {};
    bitstream.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
    bitstream.size = 0;  // deprecated; the driver sizes the buffer
    if (functions.nvEncCreateBitstreamBuffer(session, &bitstream) != NV_ENC_SUCCESS) {
      std::printf("encode: nvEncCreateBitstreamBuffer failed\n");
      functions.nvEncUnmapInputResource(session, mapped.mappedResource);
      functions.nvEncUnregisterResource(session, registered.registeredResource);
      cuda.mem_free(device_ptr);
      return;
    }

    NV_ENC_PIC_PARAMS picture {};
    picture.version = NV_ENC_PIC_PARAMS_VER;
    picture.inputWidth = width;
    picture.inputHeight = height;
    picture.inputPitch = pitch;
    picture.inputBuffer = mapped.mappedResource;
    picture.outputBitstream = bitstream.bitstreamBuffer;
    picture.bufferFmt = NV_ENC_BUFFER_FORMAT_NV12;
    picture.pictureType = NV_ENC_PIC_TYPE_IDR;
    picture.encodePicFlags = 0;
    picture.frameIdx = 0;
    picture.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;

    const auto encode_status = functions.nvEncEncodePicture(session, &picture);
    if (encode_status != NV_ENC_SUCCESS) {
      std::printf("encode: nvEncEncodePicture failed (0x%x)\n", static_cast<unsigned>(encode_status));
    }
    else {
      NV_ENC_LOCK_BITSTREAM lock {};
      lock.version = NV_ENC_LOCK_BITSTREAM_VER;
      lock.outputBitstream = bitstream.bitstreamBuffer;
      lock.doNotWait = 0;
      if (functions.nvEncLockBitstream(session, &lock) == NV_ENC_SUCCESS) {
        const auto size = lock.bitstreamSizeInBytes;
        std::printf("encode: h264 640x480 NV12 -> %u bytes, first=%02x %02x %02x %02x\n", size,
                    size > 0 ? static_cast<std::uint8_t *>(lock.bitstreamBufferPtr)[0] : 0,
                    size > 1 ? static_cast<std::uint8_t *>(lock.bitstreamBufferPtr)[1] : 0,
                    size > 2 ? static_cast<std::uint8_t *>(lock.bitstreamBufferPtr)[2] : 0,
                    size > 3 ? static_cast<std::uint8_t *>(lock.bitstreamBufferPtr)[3] : 0);
        functions.nvEncUnlockBitstream(session, lock.outputBitstream);
      }
      else {
        std::printf("encode: nvEncLockBitstream failed\n");
      }
    }

    functions.nvEncDestroyBitstreamBuffer(session, bitstream.bitstreamBuffer);
    functions.nvEncUnmapInputResource(session, mapped.mappedResource);
    functions.nvEncUnregisterResource(session, registered.registeredResource);
    cuda.mem_free(device_ptr);
    // The encoder itself is destroyed by main(); destroying it here made the second
    // nvEncDestroyEncoder segfault inside the driver.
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

  encode_smoke_test(functions, cuda, session);

  functions.nvEncDestroyEncoder(session);
  void *popped = nullptr;
  cuda.pop(&popped);
  cuda.release(cuda.device);
  return 0;
}
