/**
 * @file src/nvenc/linux/nvenc_cuda.h
 * @brief Declarations for the standalone NVENC encoder on Linux (CUDA input).
 *
 * Windows reaches NVENC through D3D11 surfaces or Direct3D/CUDA interop. Linux capture frames are
 * either CUDA device memory (NvFBC, cuda.cu kernels) or plain RAM; both end up in a registered CUDA
 * device pointer, so this encoder replaces the D3D11 interop layer with a CUDA-only one.
 */
#pragma once

#include "../common_impl/nvenc_base.h"

#include <cstdint>
#include <memory>

#include <ffnvcodec/dynlink_cuda.h>

namespace nvenc {

  /**
   * @brief Subset of the CUDA driver API the encoder needs.
   *        Loaded from libcuda.so.1 so that a build without the toolkit still links.
   */
  struct cuda_api_t {
    tcuInit *cuInit = nullptr;
    tcuDeviceGet *cuDeviceGet = nullptr;
    tcuCtxCreate_v2 *cuCtxCreate = nullptr;
    tcuCtxDestroy_v2 *cuCtxDestroy = nullptr;
    tcuCtxPushCurrent_v2 *cuCtxPushCurrent = nullptr;
    tcuCtxPopCurrent_v2 *cuCtxPopCurrent = nullptr;
    tcuMemAllocPitch_v2 *cuMemAllocPitch = nullptr;
    tcuMemFree_v2 *cuMemFree = nullptr;
    tcuMemcpy2D_v2 *cuMemcpy2D = nullptr;
    int device = 0;
  };

  /**
   * @brief Standalone NVENC encoder writing on a CUDA context.
   *
   * The registered input surface is a linear CUDA allocation holding the frame in the negotiated
   * planar format. The platform encode device owns the copy into that surface: `input_surface()`
   * and `input_pitch()` describe it, `input_layout()` says how many rows it has.
   */
  class nvenc_cuda final: public nvenc_base {
  public:
    nvenc_cuda();
    ~nvenc_cuda() override;

    /**
     * @brief CUDA device pointer registered as the NVENC input surface.
     */
    CUdeviceptr
    input_surface() const {
      return cuda_surface;
    }

    /**
     * @brief Row stride of the input surface in bytes.
     */
    std::uint32_t
    input_pitch() const {
      return static_cast<std::uint32_t>(cuda_surface_pitch);
    }

    /**
     * @brief Number of rows in the input surface (planes are stacked in one allocation).
     */
    std::uint32_t
    input_rows() const {
      return input_rows_;
    }

    /**
     * @brief Bytes in one row of a plane in the negotiated format.
     */
    std::uint32_t
    input_row_bytes() const {
      return input_row_bytes_;
    }

    /**
     * @brief Upload one plane of a host frame into the registered surface.
     *
     * @param src          Host pointer to the first byte of the plane.
     * @param src_pitch    Host row stride in bytes.
     * @param dst_offset   Byte offset of the plane inside the surface.
     * @param row_bytes    Bytes copied per row (must fit inside the surface pitch).
     * @param rows         Rows to copy.
     * @return `false` when the surface is not allocated or the context could not be pushed.
     */
    bool
    upload_host_plane(const std::uint8_t *src, std::size_t src_pitch, std::size_t dst_offset,
      std::size_t row_bytes, std::size_t rows);

    void
    use_external_context(CUcontext context) {
      external_context = context;
    }

    /**
     * @brief Push the encoder's CUDA context, run `body`, pop it again.
     * @return `false` when the context could not be pushed.
     */
    template<typename Body>
    bool
    with_context(Body &&body) {
      if (!cuda.cuCtxPushCurrent || cuda.cuCtxPushCurrent(cuda_context) != CUDA_SUCCESS) {
        return false;
      }
      body();
      cuda.cuCtxPopCurrent(nullptr);
      return true;
    }

  private:
    bool
    init_library() override;

    bool
    create_and_register_input_buffer() override;

    /**
     * @brief Row width, row count and NVENC buffer format for the negotiated input format.
     */
    void
    compute_input_layout(std::uint32_t &row_bytes, std::uint32_t &rows, NV_ENC_BUFFER_FORMAT &format) const;

    cuda_api_t cuda;
    void *cuda_library = nullptr;
    void *encode_library = nullptr;
    CUcontext cuda_context = nullptr;
    CUcontext external_context = nullptr;
    bool owns_context = false;

    CUdeviceptr cuda_surface = 0;
    std::size_t cuda_surface_pitch = 0;
    std::uint32_t input_rows_ = 0;
    std::uint32_t input_row_bytes_ = 0;
  };

}  // namespace nvenc
