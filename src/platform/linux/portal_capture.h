/**
 * @file src/platform/linux/portal_capture.h
 * @brief PipeWire frame consumer for a portal ScreenCast session.
 *
 * The portal's `OpenPipeWireRemote` hands out a descriptor to the PipeWire daemon and `Start`
 * names the node the compositor feeds. This class connects to that daemon, targets the node and
 * republishes the frames as plain rows (BGRA, top-down) so the rest of the capture stack never
 * has to know about PipeWire.
 *
 * Available only when libpipewire is present; see SUNSHINE_HAVE_PIPEWIRE.
 */
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace platf::linux_portal {

  // One BGRA frame, rows copied out of the PipeWire buffer.
  struct captured_frame_t {
    int width { 0 };
    int height { 0 };
    int stride { 0 };
    std::uint64_t timestamp_ns { 0 };
    std::vector<std::uint8_t> pixels;
  };

  /**
   * @brief Copy a captured frame into a caller-owned image buffer.
   *
   * Rows are copied top-down; when the source stride differs from the destination's, the
   * narrower of the two is copied. Bytes the frame does not cover stay zeroed, so a truncated or
   * short frame is padded instead of leaving stale pixels behind.
   *
   * @param dst Destination pixels (may be null).
   * @param dst_stride Bytes per destination row.
   * @param dst_height Destination rows.
   * @param frame The captured frame to copy from.
   */
  inline void
  copy_frame_rows(std::uint8_t *dst, int dst_stride, int dst_height, const captured_frame_t &frame) {
    if (!dst || dst_stride <= 0 || dst_height <= 0) {
      return;
    }

    const auto dst_row = static_cast<std::size_t>(dst_stride);
    const auto src_row = static_cast<std::size_t>(frame.stride > 0 ? frame.stride : dst_stride);
    const auto rows = std::min(static_cast<std::size_t>(frame.height), static_cast<std::size_t>(dst_height));
    const auto copy = std::min(dst_row, src_row);
    const auto available = frame.pixels.size();

    for (std::size_t y = 0; y < rows; ++y) {
      auto *out = dst + y * dst_row;
      const auto src_offset = y * src_row;
      if (src_offset < available) {
        const auto n = std::min(copy, available - src_offset);
        std::memcpy(out, frame.pixels.data() + src_offset, n);
        std::memset(out + n, 0, dst_row - n);
      }
      else {
        std::memset(out, 0, dst_row);
      }
    }

    for (std::size_t y = rows; y < static_cast<std::size_t>(dst_height); ++y) {
      std::memset(dst + y * dst_row, 0, dst_row);
    }
  }

  /**
   * @brief One PipeWire connection consuming a single video node.
   */
  class capture_t {
  public:
    /**
     * @param node_id Node id from `screencast_t::start()`.
     * @param remote_fd Descriptor from `open_pipewire_remote()`, or -1 to use the default daemon
     *                  socket (which is what tests that do not involve the portal use).
     * @param width Height the requested stream should be negotiated at.
     * @param height See width.
     * @param error Filled with the reason on failure.
     */
    static std::unique_ptr<capture_t>
    open(std::uint32_t node_id, int remote_fd, int width, int height, std::string *error);

    ~capture_t();

    capture_t(const capture_t &) = delete;
    capture_t &
    operator=(const capture_t &) = delete;

    /**
     * @brief Wait for the next frame.
     * @param timeout How long to wait; frames that arrive earlier are returned immediately.
     * @param error Filled when the stream failed (as opposed to the timeout expiring).
     */
    std::optional<captured_frame_t>
    next_frame(std::chrono::milliseconds timeout, std::string *error);

  private:
    capture_t();

    struct impl_t;
    std::unique_ptr<impl_t> impl;
  };

}  // namespace platf::linux_portal
