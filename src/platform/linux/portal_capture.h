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

#include <chrono>
#include <cstdint>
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
