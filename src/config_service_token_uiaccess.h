#pragma once

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>

namespace service_token_uiaccess {
  inline constexpr std::string_view key { "service_token_uiaccess" };
  inline constexpr bool default_enabled = false;

  inline bool
  parse(std::string_view value) {
    std::string normalized { value };
    std::transform(normalized.begin(), normalized.end(), normalized.begin(), [](unsigned char ch) {
      return static_cast<char>(std::tolower(ch));
    });
    return normalized == "true" || normalized == "yes" || normalized == "enable" ||
           normalized == "enabled" || normalized == "on" || normalized == "1";
  }
}  // namespace service_token_uiaccess
