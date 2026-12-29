/**
 * @file src/streaming/fec_shards.h
 * @brief Assemble one planned video block for batched sends.
 */
#pragma once

#include "fec.h"
#include "src/platform/datagram_send.h"
#include "src/utility.h"

#include <algorithm>
#include <cstring>
#include <rs.h>
#include <stdexcept>

namespace stream::fec {
  using rs_t = util::safe_ptr<reed_solomon, [](reed_solomon *rs) { reed_solomon_release(rs); }>;

  struct fec_t {
    size_t data_shards;
    size_t prefixsize;
    util::buffer_t<char> shards;
    util::buffer_t<char> headers;
    util::buffer_t<uint8_t *> shards_p;

    std::vector<platf::buffer_descriptor_t> payload_buffers;

    char *
    data(size_t el) {
      return (char *) shards_p[el];
    }

    char *
    prefix(size_t el) {
      return prefixsize ? &headers[el * prefixsize] : nullptr;
    }

    size_t
    size() const {
      return shards_p.size();
    }

    size_t
    parity_in(size_t first, size_t count) const {
      return first + count - std::clamp(data_shards, first, first + count);
    }
  };

  inline fec_t
  encode(const video_fec::block_t &block, const video_fec::block_slice_t &slice, size_t blocksize, size_t prefixsize) {
    const auto payload = slice.payload;
    const auto full = payload.size() / blocksize;
    const auto tail = payload.size() % blocksize;
    const auto data = full + (tail != 0);
    // Only unprotected PyroWave blocks can be split across sends.
    if (slice.first_shard + data > block.data || (block.parity && data != block.data)) {
      throw std::invalid_argument("FEC slice does not match planned block");
    }

    // Reference complete packets in place. The zero-initialized second buffer
    // holds the partial packet (if any), followed by all parity packets.
    const auto count = data + block.parity;
    fec_t result {
      data,
      prefixsize,
      util::buffer_t<char> { (count - full) * blocksize },
      util::buffer_t<char> { count * prefixsize },
      util::buffer_t<uint8_t *> { count },
      {},
    };
    result.payload_buffers = { { payload.data(), full * blocksize }, { result.shards.begin(), result.shards.size() } };
    auto **packets = result.shards_p.begin();
    for (size_t i = 0; i < full; ++i) {
      packets[i] = reinterpret_cast<uint8_t *>(const_cast<char *>(payload.data()) + i * blocksize);
    }
    for (size_t i = full; i < count; ++i) {
      packets[i] = reinterpret_cast<uint8_t *>(result.shards.begin() + (i - full) * blocksize);
    }
    if (tail) std::memcpy(packets[full], payload.data() + full * blocksize, tail);

    if (block.parity) {
      rs_t rs { reed_solomon_new(data, block.parity) };
      if (!rs || reed_solomon_encode(rs.get(), packets, count, blocksize) != 0) {
        throw std::runtime_error("Failed to encode video FEC block");
      }
    }
    return result;
  }
}  // namespace stream::fec
