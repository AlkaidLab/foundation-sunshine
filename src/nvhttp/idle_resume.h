#pragma once

#include <charconv>
#include <optional>
#include <string_view>

namespace nvhttp::idle_resume {
  inline std::optional<int>
  parse_app_id(std::string_view raw) {
    if (raw.empty()) return std::nullopt;
    int id {};
    const auto *last = raw.data() + raw.size();
    const auto [end, ec] = std::from_chars(raw.data(), last, id);
    if (ec != std::errc {} || end != last || id <= 0) return std::nullopt;
    return id;
  }
}  // namespace nvhttp::idle_resume
