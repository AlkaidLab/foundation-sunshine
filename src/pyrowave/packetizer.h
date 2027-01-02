/**
 * @file src/pyrowave/packetizer.h
 * @brief Packetization boundary between PyroWave frames and Sunshine video packets.
 */
#pragma once

#include "packet.h"

#include <memory>
#include <functional>

namespace pyrowave {

  // input spans the final frame. Only ready_bytes can be read before resume()
  // fills the remainder. The optional wire prefix consists of whole PYRF packets.
  struct packetization_feed_t {
    std::size_t ready_bytes;
    std::function<bool(std::span<const std::uint8_t>)> resume;
  };

  class packetizer_t {
  public:
    virtual ~packetizer_t() = default;

    [[nodiscard]] virtual packetization_result_t
    packetize(
      const encoded_frame_t &frame,
      const packetization_request_t &request) noexcept = 0;

    // Input is consumed synchronously; the result owns its output storage.
    [[nodiscard]] virtual packetization_result_t
    packetize_borrowed(
      const encoded_frame_t &frame,
      std::span<const std::uint8_t> input,
      const packetization_request_t &request,
      const packetization_feed_t *feed = nullptr) noexcept = 0;

    virtual void
    reset() noexcept = 0;
  };

  /**
   * Create the stateless server transport packetizer used by the experimental
   * path. It wraps an already encoded frame and never selects a legacy codec.
   */
  [[nodiscard]] std::unique_ptr<packetizer_t>
  make_transport_packetizer();

}  // namespace pyrowave
