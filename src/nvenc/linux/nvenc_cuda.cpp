/**
 * @file src/nvenc/linux/nvenc_cuda.cpp
 * @brief Definitions for the standalone NVENC encoder on Linux (CUDA input).
 */
#include "nvenc_cuda.h"

#include "../common_impl/nvenc_utils.h"

#include <dlfcn.h>

#include <cstring>

namespace {

  using create_instance_fn = NVENCSTATUS (*)(NV_ENCODE_API_FUNCTION_LIST *);

  void *
  open_first_of(std::initializer_list<const char *> names) {
    for (auto name: names) {
      if (auto *handle = dlopen(name, RTLD_NOW | RTLD_LOCAL)) {
        return handle;
      }
    }
    return nullptr;
  }

  template<typename T>
  bool
  bind_symbol(void *library, const char *name, T &slot) {
    slot = reinterpret_cast<T>(dlsym(library, name));
    return slot != nullptr;
  }

}  // namespace

namespace nvenc {

  nvenc_cuda::nvenc_cuda():
      nvenc_base(NV_ENC_DEVICE_TYPE_CUDA) {
  }

  nvenc_cuda::~nvenc_cuda() {
    // nvenc_base's destructor is intentionally empty; every caller must destroy explicitly.
    if (encoder) {
      destroy_encoder();
    }

    if (cuda_surface) {
      with_context([this] { cuda.cuMemFree(cuda_surface); });
      cuda_surface = 0;
    }

    if (owns_context && cuda_context && cuda.cuCtxDestroy) {
      cuda.cuCtxDestroy(cuda_context);
    }

    if (cuda_library) {
      dlclose(cuda_library);
    }
    if (encode_library) {
      dlclose(encode_library);
    }
  }

  bool
  nvenc_cuda::init_library() {
    encode_library = open_first_of({ "libnvidia-encode.so.1", "libnvidia-encode.so" });
    if (!encode_library) {
      BOOST_LOG(error) << "NvEnc: couldn't load libnvidia-encode.so: " << dlerror();
      return false;
    }

    create_instance_fn create_instance = nullptr;
    decltype(&NvEncodeAPIGetMaxSupportedVersion) get_max_version = nullptr;
    if (!bind_symbol(encode_library, "NvEncodeAPICreateInstance", create_instance) ||
        !bind_symbol(encode_library, "NvEncodeAPIGetMaxSupportedVersion", get_max_version)) {
      BOOST_LOG(error) << "NvEnc: libnvidia-encode.so is missing its API entry points";
      return false;
    }

    std::uint32_t driver_api_version = 0;
    if (get_max_version(&driver_api_version) != NV_ENC_SUCCESS) {
      BOOST_LOG(error) << "NvEnc: failed to query the driver's NVENC API version";
      return false;
    }
    if (driver_api_version < NVENCAPI_VERSION) {
      BOOST_LOG(error) << "NvEnc: the driver only supports NVENC API "
                       << driver_api_version / 100 << '.' << driver_api_version % 100
                       << ", this build needs " << NVENCAPI_MAJOR_VERSION << '.' << NVENCAPI_MINOR_VERSION;
      return false;
    }

    auto functions = std::make_shared<NV_ENCODE_API_FUNCTION_LIST>();
    std::memset(functions.get(), 0, sizeof(*functions));
    functions->version = NV_ENCODE_API_FUNCTION_LIST_VER;
    if (auto status = create_instance(functions.get()); status != NV_ENC_SUCCESS) {
      BOOST_LOG(error) << "NvEnc: NvEncodeAPICreateInstance() failed: " << static_cast<int>(status);
      return false;
    }
    nvenc = std::move(functions);

    cuda_library = open_first_of({ "libcuda.so.1", "libcuda.so" });
    if (!cuda_library) {
      BOOST_LOG(error) << "NvEnc: couldn't load libcuda.so: " << dlerror();
      return false;
    }
    if (!bind_symbol(cuda_library, "cuInit", cuda.cuInit) ||
        !bind_symbol(cuda_library, "cuDeviceGet", cuda.cuDeviceGet) ||
        !bind_symbol(cuda_library, "cuCtxCreate_v2", cuda.cuCtxCreate) ||
        !bind_symbol(cuda_library, "cuCtxDestroy_v2", cuda.cuCtxDestroy) ||
        !bind_symbol(cuda_library, "cuCtxPushCurrent_v2", cuda.cuCtxPushCurrent) ||
        !bind_symbol(cuda_library, "cuCtxPopCurrent_v2", cuda.cuCtxPopCurrent) ||
        !bind_symbol(cuda_library, "cuMemAllocPitch_v2", cuda.cuMemAllocPitch) ||
        !bind_symbol(cuda_library, "cuMemFree_v2", cuda.cuMemFree) ||
        !bind_symbol(cuda_library, "cuMemcpy2D_v2", cuda.cuMemcpy2D)) {
      BOOST_LOG(error) << "NvEnc: libcuda.so is missing a required entry point";
      return false;
    }

    if (auto status = cuda.cuInit(0); status != CUDA_SUCCESS) {
      BOOST_LOG(error) << "NvEnc: cuInit() failed: " << static_cast<int>(status);
      return false;
    }
    if (auto status = cuda.cuDeviceGet(&cuda.device, 0); status != CUDA_SUCCESS) {
      BOOST_LOG(error) << "NvEnc: no CUDA device: " << static_cast<int>(status);
      return false;
    }
    if (external_context) {
      cuda_context = external_context;
      device = cuda_context;
      return true;
    }

    CUcontext context = nullptr;
    if (auto status = cuda.cuCtxCreate(&context, 0, cuda.device); status != CUDA_SUCCESS) {
      BOOST_LOG(error) << "NvEnc: cuCtxCreate() failed: " << static_cast<int>(status);
      return false;
    }
    cuda_context = context;
    owns_context = true;

    device = cuda_context;
    return true;
  }

  void
  nvenc_cuda::compute_input_layout(std::uint32_t &row_bytes, std::uint32_t &rows, NV_ENC_BUFFER_FORMAT &format) const {
    // Planar layouts are stacked in one allocation: Y plane first, then chroma.
    switch (encoder_params.buffer_format) {
      case NV_ENC_BUFFER_FORMAT_NV12:
        row_bytes = encoder_params.width;
        rows = encoder_params.height * 3 / 2;
        format = NV_ENC_BUFFER_FORMAT_NV12;
        break;

      case NV_ENC_BUFFER_FORMAT_YUV420_10BIT:
        row_bytes = encoder_params.width * 2;
        rows = encoder_params.height * 3 / 2;
        format = NV_ENC_BUFFER_FORMAT_YUV420_10BIT;
        break;

      case NV_ENC_BUFFER_FORMAT_YUV444:
        row_bytes = encoder_params.width;
        rows = encoder_params.height * 3;
        format = NV_ENC_BUFFER_FORMAT_YUV444;
        break;

      case NV_ENC_BUFFER_FORMAT_YUV444_10BIT:
        row_bytes = encoder_params.width * 2;
        rows = encoder_params.height * 3;
        format = NV_ENC_BUFFER_FORMAT_YUV444_10BIT;
        break;

      default:
        row_bytes = 0;
        rows = 0;
        format = NV_ENC_BUFFER_FORMAT_UNDEFINED;
        break;
    }
  }

  bool
  nvenc_cuda::upload_host_plane(const std::uint8_t *src, std::size_t src_pitch, std::size_t dst_offset,
    std::size_t row_bytes, std::size_t rows) {
    if (!cuda_surface || !cuda.cuMemcpy2D) {
      return false;
    }
    if (row_bytes > cuda_surface_pitch || dst_offset + (rows - 1) * cuda_surface_pitch + row_bytes >
                                            static_cast<std::size_t>(input_rows_) * cuda_surface_pitch) {
      BOOST_LOG(error) << "NvEnc: plane upload out of bounds";
      return false;
    }

    bool copied = false;
    // The destination pitch is the surface stride, so a narrow plane stays inside its rows.
    with_context([&] {
      CUDA_MEMCPY2D copy = {};
      copy.srcMemoryType = CU_MEMORYTYPE_HOST;
      copy.srcHost = src;
      copy.srcPitch = src_pitch;
      copy.dstMemoryType = CU_MEMORYTYPE_DEVICE;
      copy.dstDevice = cuda_surface + dst_offset;
      copy.dstPitch = cuda_surface_pitch;
      copy.WidthInBytes = row_bytes;
      copy.Height = rows;
      copied = cuda.cuMemcpy2D(&copy) == CUDA_SUCCESS;
    });
    if (!copied) {
      BOOST_LOG(error) << "NvEnc: cuMemcpy2D() failed to upload the input plane";
    }
    return copied;
  }

  bool
  nvenc_cuda::create_and_register_input_buffer() {
    NV_ENC_BUFFER_FORMAT format = NV_ENC_BUFFER_FORMAT_UNDEFINED;
    compute_input_layout(input_row_bytes_, input_rows_, format);
    if (format == NV_ENC_BUFFER_FORMAT_UNDEFINED || input_row_bytes_ == 0 || input_rows_ == 0) {
      BOOST_LOG(error) << "NvEnc: unsupported input buffer format " << static_cast<int>(encoder_params.buffer_format);
      return false;
    }

    bool allocated = false;
    if (!with_context([&] {
          // cuMemAllocPitch's width argument is bytes for linear allocations.
          allocated = cuda.cuMemAllocPitch(&cuda_surface, &cuda_surface_pitch, input_row_bytes_, input_rows_, 16) ==
                      CUDA_SUCCESS;
        })) {
      BOOST_LOG(error) << "NvEnc: couldn't push the CUDA context";
      return false;
    }
    if (!allocated || !cuda_surface) {
      BOOST_LOG(error) << "NvEnc: cuMemAllocPitch() failed";
      return false;
    }

    NV_ENC_REGISTER_RESOURCE register_resource = { NV_ENC_REGISTER_RESOURCE_VER };
    register_resource.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_CUDADEVICEPTR;
    register_resource.width = encoder_params.width;
    register_resource.height = encoder_params.height;
    register_resource.pitch = static_cast<std::uint32_t>(cuda_surface_pitch);
    register_resource.resourceToRegister = reinterpret_cast<void *>(cuda_surface);
    register_resource.bufferFormat = format;
    register_resource.bufferUsage = NV_ENC_INPUT_IMAGE;

    if (nvenc_failed(nvenc->nvEncRegisterResource(encoder, &register_resource))) {
      BOOST_LOG(error) << "NvEnc: NvEncRegisterResource() failed: " << last_nvenc_error_string;
      return false;
    }

    registered_input_buffer = register_resource.registeredResource;
    return true;
  }

}  // namespace nvenc
