#pragma once

#include <optional>

namespace display_device {
  enum class physical_screen_mode_e { follow_host, off, artwork };

  // One authenticated launch or resume selects the physical outputs' policy.
  template<class Query>
  std::optional<physical_screen_mode_e>
  parse_physical_screen_mode(const Query &query) {
    const auto [first, end] = query.equal_range("physicalScreenMode");
    if (first == end) return physical_screen_mode_e::follow_host;
    auto next = first;
    if (++next != end) return std::nullopt;
    if (first->second == "off") return physical_screen_mode_e::off;
    if (first->second == "artwork") return physical_screen_mode_e::artwork;
    return std::nullopt;
  }

  constexpr bool
  use_physical_screen_artwork(physical_screen_mode_e mode, bool host_setting) {
    return mode == physical_screen_mode_e::follow_host ? host_setting : mode == physical_screen_mode_e::artwork;
  }
}  // namespace display_device
