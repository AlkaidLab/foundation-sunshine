#pragma once

#include <algorithm>
#include <compare>
#include <cstdint>
#include <optional>
#include <set>

namespace platf::privacy_screen::detail {
  // Pixels in the per-monitor-aware desktop, with exclusive right and bottom edges.
  struct bounds_t {
    std::int32_t left, top, right, bottom;
    auto operator<=>(const bounds_t &) const = default;
  };

  using layout_t = std::set<bounds_t>;

  enum class cursor_clip_e {
    game_limit,
    session_limit,
    confine_to_vdd
  };

  inline cursor_clip_e
  cursor_clip_action(const bounds_t &current, const bounds_t &desktop, const bounds_t &vdd, bool owned) {
    if (current == vdd && owned) return cursor_clip_e::session_limit;
    if (current == desktop && current != vdd) return cursor_clip_e::confine_to_vdd;
    return cursor_clip_e::game_limit;
  }

  inline bool
  has_separate_outputs(const std::optional<bounds_t> &capture, const layout_t &covered) {
    // A headless host has nothing to cover. Keep monitoring for a hot-plug.
    if (!capture) return false;
    return std::none_of(covered.begin(), covered.end(), [&](const auto &screen) {
      return screen.left < capture->right && screen.right > capture->left &&
             screen.top < capture->bottom && screen.bottom > capture->top;
    });
  }

  inline bounds_t
  fit_picture(int image_width, int image_height, int client_width, int client_height) {
    if (std::min({ image_width, image_height, client_width, client_height }) <= 0) return {};
    const auto width = std::clamp<std::int64_t>(std::int64_t(client_height) * image_width / image_height, 1, client_width);
    const auto height = std::clamp<std::int64_t>(std::int64_t(client_width) * image_height / image_width, 1, client_height);
    const int left = (client_width - int(width)) / 2;
    const int top = (client_height - int(height)) / 2;
    return { left, top, left + int(width), top + int(height) };
  }
}  // namespace platf::privacy_screen::detail
