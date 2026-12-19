#pragma once

#include "config_session_binding.h"

#include <string_view>

namespace service_token_uiaccess {
  inline constexpr std::string_view key { "service_token_uiaccess" };
  inline constexpr bool default_enabled = false;

  // Use the same numeric 0/1 syntax as session_binding. Invalid values leave
  // UIAccess disabled.
  inline constexpr bool
  parse(std::string_view value) {
    return config_session_binding::parse(value).value_or(config_session_binding::mode_e::automatic) ==
           config_session_binding::mode_e::console;
  }
}  // namespace service_token_uiaccess
