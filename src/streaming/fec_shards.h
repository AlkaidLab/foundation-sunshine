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
    size_t nr_shards;

    size_t blocksize;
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
      return nr_shards;
    }

    size_t
    parity_in(size_t first, size_t count) const {
      return first + count - std::clamp(data_shards, first, first + count);
    }
  };

  inline fec_t
  encode(const video_fec::block_t &block, const video_fec::block_slice_t &slice, size_t blocksize, size_t prefixsize) {
    const auto payload = slice.payload;
    const auto pad = payload.size() % blocksize != 0;
    const auto aligned_data_shards = payload.size() / blocksize;
    const auto data_shards = aligned_data_shards + (pad ? 1 : 0);
    // Only unprotected PyroWave blocks can be split across sends.
    if (slice.first_shard + data_shards > block.data || (block.parity && data_shards != block.data)) {
      throw std::invalid_argument("FEC slice does not match planned block");
    }
    const auto parity_shards = block.parity;

    const auto nr_shards = data_shards + parity_shards;

    // If we need to store a zero-padded data shard, allocate that first to
    // keep the shards in order and reduce buffer fragmentation
    auto parity_shard_offset = pad ? 1 : 0;
    util::buffer_t<char> shards { (parity_shard_offset + parity_shards) * blocksize };
    util::buffer_t<uint8_t *> shards_p { nr_shards };
    std::vector<platf::buffer_descriptor_t> payload_buffers;
    payload_buffers.reserve(2);

    // Point into the payload buffer for all except the final padded data shard
    auto next = std::begin(payload);
    for (size_t x = 0; x < aligned_data_shards; ++x) {
      shards_p[x] = (uint8_t *) next;
      next += blocksize;
    }
    payload_buffers.emplace_back(std::begin(payload), aligned_data_shards * blocksize);

    // If the last data shard needs to be zero-padded, we must use the shards buffer
    if (pad) {
      shards_p[aligned_data_shards] = (uint8_t *) &shards[0];

      // GCC doesn't figure out that std::copy_n() can be replaced with memcpy() here
      // and ends up compiling a horribly slow element-by-element copy loop, so we
      // help it by using memcpy()/memset() directly.
      auto copy_len = std::min<size_t>(blocksize, std::end(payload) - next);
      std::memcpy(shards_p[aligned_data_shards], next, copy_len);
      if (copy_len < blocksize) {
        // Zero any additional space after the end of the payload
        std::memset(shards_p[aligned_data_shards] + copy_len, 0, blocksize - copy_len);
      }
    }

    // Add a payload buffer describing the shard buffer
    payload_buffers.emplace_back(std::begin(shards), shards.size());

    if (parity_shards) {
      // Point into our allocated buffer for the parity shards
      for (auto x = 0; x < parity_shards; ++x) {
        shards_p[data_shards + x] = (uint8_t *) &shards[(parity_shard_offset + x) * blocksize];
      }

      // packets = parity_shards + data_shards
      rs_t rs { reed_solomon_new(data_shards, parity_shards) };

      if (!rs || reed_solomon_encode(rs.get(), shards_p.begin(), nr_shards, blocksize) != 0) {
        throw std::runtime_error("Failed to encode video FEC block");
      }
    }

    return {
      data_shards,
      nr_shards,
      blocksize,
      prefixsize,
      std::move(shards),
      util::buffer_t<char> { nr_shards * prefixsize },
      std::move(shards_p),
      std::move(payload_buffers),
    };
  }
}  // namespace stream::fec
