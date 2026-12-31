#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace remote_connect {
  inline bool
  valid_peer_name(std::string_view name) {
    if (name.size() > 192) return false;
    std::size_t character_count = 0;
    for (std::size_t index = 0; index < name.size();) {
      const auto first = static_cast<unsigned char>(name[index]);
      std::uint32_t code_point = 0;
      std::size_t byte_count = 0;
      if (first < 0x80) {
        code_point = first;
        byte_count = 1;
      }
      else if ((first & 0xe0) == 0xc0) {
        code_point = first & 0x1f;
        byte_count = 2;
      }
      else if ((first & 0xf0) == 0xe0) {
        code_point = first & 0x0f;
        byte_count = 3;
      }
      else if ((first & 0xf8) == 0xf0) {
        code_point = first & 0x07;
        byte_count = 4;
      }
      else {
        return false;
      }
      if (index + byte_count > name.size()) return false;
      for (std::size_t offset = 1; offset < byte_count; ++offset) {
        const auto next = static_cast<unsigned char>(name[index + offset]);
        if ((next & 0xc0) != 0x80) return false;
        code_point = (code_point << 6) | (next & 0x3f);
      }
      if ((byte_count == 2 && code_point < 0x80) || (byte_count == 3 && code_point < 0x800) ||
          (byte_count == 4 && code_point < 0x10000) || code_point > 0x10ffff ||
          (code_point >= 0xd800 && code_point <= 0xdfff) || code_point < 0x20 ||
          (code_point >= 0x7f && code_point <= 0x9f) || ++character_count > 48) return false;
      index += byte_count;
    }
    return true;
  }

  inline std::string
  peer_name_key(std::string_view name) {
    std::string key(name);
    for (auto &character : key) {
      const auto byte = static_cast<unsigned char>(character);
      if (byte >= 'A' && byte <= 'Z') character = static_cast<char>(byte + ('a' - 'A'));
    }
    return key;
  }
}
