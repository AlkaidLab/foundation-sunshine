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

  // Artwork streams a physical display under a capture-excluded cover. With the
  // host setting, it replaces a stream that would otherwise own an exclusive VDD.
  constexpr bool
  streams_physical_artwork(physical_screen_mode_e mode, bool host_setting, bool exclusive_vdd, int custom_screen_mode) {
    return mode == physical_screen_mode_e::artwork || (mode == physical_screen_mode_e::follow_host && (custom_screen_mode < 0 || custom_screen_mode > 4) && host_setting && exclusive_vdd);
  }
}  // namespace display_device
