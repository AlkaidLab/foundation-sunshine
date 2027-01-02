/**
 * @file src/streaming/control_packet.h
 * @brief Borrowed views of incoming control messages.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string_view>

#include "src/utility.h"

namespace streaming {
  struct control_packet_t {
    std::uint16_t type;
    std::string_view payload;
  };

  // The caller keeps the ENet packet alive through dispatch.
  inline std::optional<control_packet_t>
  parse_control_packet(const std::uint8_t *data, std::size_t size) {
    std::uint16_t type;
    if (!data || size < sizeof(type)) return std::nullopt;
    std::memcpy(&type, data, sizeof(type));
    return control_packet_t { type, { reinterpret_cast<const char *>(data + sizeof(type)), size - sizeof(type) } };
  }

  // Legacy input uses a big-endian length. Encrypted control uses a
  // little-endian length which also counts the sequence number.
  inline std::optional<std::string_view>
  parse_input_block(std::string_view payload, std::size_t tag_size) {
    std::uint32_t length;
    if (payload.size() < sizeof(length)) return std::nullopt;
    std::memcpy(&length, payload.data(), sizeof(length));
    length = util::endian::big(length);
    payload.remove_prefix(sizeof(length));
    if (length < tag_size || length > payload.size()) return std::nullopt;
    return payload.substr(0, length);
  }

  struct encrypted_control_t {
    std::uint32_t seq;
    std::string_view tagged_cipher;
  };

  inline std::optional<encrypted_control_t>
  parse_encrypted_control(std::string_view payload, std::size_t min_cipher_size) {
    std::uint16_t length;
    std::uint32_t seq;
    if (payload.size() < sizeof(length)) return std::nullopt;
    std::memcpy(&length, payload.data(), sizeof(length));
    length = util::endian::little(length);
    payload.remove_prefix(sizeof(length));
    if (length > payload.size() || length < sizeof(seq) || length - sizeof(seq) < min_cipher_size) return std::nullopt;
    std::memcpy(&seq, payload.data(), sizeof(seq));
    return encrypted_control_t { util::endian::little(seq), payload.substr(sizeof(seq), length - sizeof(seq)) };
  }
}  // namespace streaming
