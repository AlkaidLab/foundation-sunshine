/**
 * @file src/mouse_mode_logic.h
 * @brief Platform-independent mouse input mode decision and debouncing logic.
 */
#pragma once

#include "streaming/mouse_mode_protocol.h"

#include <chrono>
#include <cstdint>
#include <string_view>

namespace mouse_mode {
  using mode_e = streaming::mouse_mode_protocol::mode_e;
  using reason_e = streaming::mouse_mode_protocol::reason_e;

  enum class detail_reason_e : std::uint8_t {
    desktop = 0,
    inactive_desktop = 1,
    fullscreen_fallback = 2,
    fullscreen_cursor_hidden = 3,
    cursor_clipped = 5,
    window_clip = 6,
    window_mouse_capture = 7,
  };

  inline constexpr std::string_view
  detail_reason_name(detail_reason_e detail) noexcept {
    switch (detail) {
      case detail_reason_e::inactive_desktop:
        return "inactive_desktop";
      case detail_reason_e::fullscreen_fallback:
        return "fullscreen_fallback";
      case detail_reason_e::fullscreen_cursor_hidden:
        return "fullscreen_cursor_hidden";
      case detail_reason_e::cursor_clipped:
        return "cursor_clipped";
      case detail_reason_e::window_clip:
        return "window_clip";
      case detail_reason_e::window_mouse_capture:
        return "window_mouse_capture";
      case detail_reason_e::desktop:
      default:
        return "desktop";
    }
  }

  struct rect_t {
    std::int64_t left {};
    std::int64_t top {};
    std::int64_t right {};
    std::int64_t bottom {};

    constexpr std::int64_t
    width() const noexcept {
      return right - left;
    }

    constexpr std::int64_t
    height() const noexcept {
      return bottom - top;
    }

    constexpr bool
    valid() const noexcept {
      return right > left && bottom > top && width() <= 1'000'000 && height() <= 1'000'000;
    }
  };

  struct signals_t {
    // False when there is no active interactive foreground window (lock screen,
    // UAC secure desktop, or desktop/shell surfaces like Task View / Explorer).
    bool desktop_active = true;
    bool fullscreen_app = false;
    bool cursor_state_known = false;
    bool cursor_hidden = false;
    bool cursor_clipped = false;
    bool clip_matches_window = false;
    bool window_mouse_capture = false;
  };

  struct decision_t {
    mode_e mode { mode_e::absolute };
    reason_e reason { reason_e::desktop };
    detail_reason_e detail { detail_reason_e::desktop };

    friend bool
    operator==(const decision_t &, const decision_t &) = default;
  };

  inline constexpr std::int64_t
  abs_i64(std::int64_t v) noexcept {
    return v < 0 ? -v : v;
  }

  inline constexpr bool
  clip_on_monitor(const rect_t &clip, const rect_t &monitor) noexcept {
    // The privacy screen may confine the cursor to a smaller monitor elsewhere in the virtual desktop.
    return clip.valid() && monitor.valid() && clip.left >= monitor.left && clip.top >= monitor.top &&
           clip.right <= monitor.right && clip.bottom <= monitor.bottom;
  }

  inline constexpr bool
  is_clip_significantly_smaller(const rect_t &clip, const rect_t &monitor) noexcept {
    if (!clip_on_monitor(clip, monitor)) {
      return false;
    }
    const auto clip_area = clip.width() * clip.height();
    const auto mon_area = monitor.width() * monitor.height();
    return clip_area * 100 <= mon_area * 90 &&
           (clip.width() * 100 <= monitor.width() * 95 || clip.height() * 100 <= monitor.height() * 95);
  }

  inline constexpr bool
  rects_approx_equal(const rect_t &a, const rect_t &b) noexcept {
    constexpr int tolerance_px = 2;
    if (!a.valid() || !b.valid()) {
      return false;
    }
    return abs_i64(a.left - b.left) <= tolerance_px &&
           abs_i64(a.top - b.top) <= tolerance_px &&
           abs_i64(a.right - b.right) <= tolerance_px &&
           abs_i64(a.bottom - b.bottom) <= tolerance_px;
  }

  inline constexpr bool
  is_window_clip(const rect_t &clip, const rect_t &client, const rect_t &window, const rect_t &monitor) noexcept {
    if (!clip_on_monitor(clip, monitor) || !client.valid() ||
        rects_approx_equal(clip, monitor) || rects_approx_equal(client, monitor)) {
      return false;
    }
    return rects_approx_equal(clip, client) || rects_approx_equal(clip, window);
  }

  /**
   * @brief Decide the suggested mouse input mode from host desktop signals.
   *
   * Priority keeps visible unclipped cursors in absolute mode, avoids treating
   * Windows "hide pointer while typing" on desktop as capture, and accepts
   * windowed capture hints only when the cursor is hidden.
   */
  inline constexpr decision_t
  decide(const signals_t &s) noexcept {
    if (!s.desktop_active) {
      return { mode_e::absolute, reason_e::desktop, detail_reason_e::inactive_desktop };
    }
    if (!s.cursor_state_known) {
      if (s.fullscreen_app) {
        return { mode_e::relative, reason_e::fullscreen, detail_reason_e::fullscreen_fallback };
      }
      return { mode_e::absolute, reason_e::desktop, detail_reason_e::desktop };
    }
    if (s.cursor_hidden && s.fullscreen_app) {
      return { mode_e::relative, reason_e::cursor_hidden, detail_reason_e::fullscreen_cursor_hidden };
    }
    if (s.cursor_clipped) {
      return { mode_e::relative, reason_e::cursor_clipped, detail_reason_e::cursor_clipped };
    }
    if (s.cursor_hidden && s.clip_matches_window) {
      return { mode_e::relative, reason_e::cursor_clipped, detail_reason_e::window_clip };
    }
    if (s.cursor_hidden && s.window_mouse_capture) {
      return { mode_e::relative, reason_e::cursor_clipped, detail_reason_e::window_mouse_capture };
    }
    return { mode_e::absolute, reason_e::desktop, detail_reason_e::desktop };
  }

  /**
   * @brief Time-based debouncer filtering single-sample glitches before pushing.
   */
  struct debouncer_t {
    using clock_t = std::chrono::steady_clock;

    static constexpr std::chrono::milliseconds kConfirmForeground { 40 };
    static constexpr std::chrono::milliseconds kConfirmToRelative { 60 };
    static constexpr std::chrono::milliseconds kConfirmToAbsolute { 60 };
    static constexpr std::chrono::milliseconds kForegroundWindow { 1500 };

    int candidate_mode = -1;
    clock_t::time_point candidate_since {};
    int pushed_mode = -1;
    bool has_foreground_change = false;
    clock_t::time_point last_foreground_change {};
    clock_t::time_point next_due {};

    bool
    has_pending_transition() const noexcept {
      return candidate_mode != -1 && candidate_mode != pushed_mode;
    }

    bool
    update(clock_t::time_point now, mode_e mode, bool foreground_changed, bool force) noexcept {
      const int mode_value = static_cast<int>(mode);
      if (mode_value != candidate_mode) {
        candidate_mode = mode_value;
        candidate_since = now;
      }
      if (foreground_changed) {
        has_foreground_change = true;
        last_foreground_change = now;
      }

      auto required = kConfirmToAbsolute;
      if (pushed_mode == -1 || (has_foreground_change && (now - last_foreground_change) <= kForegroundWindow)) {
        required = kConfirmForeground;
      }
      else if (mode == mode_e::relative) {
        required = kConfirmToRelative;
      }
      next_due = candidate_since + required;

      if (force) {
        pushed_mode = mode_value;
        return true;
      }
      if (mode_value == pushed_mode) {
        return false;
      }
      if (now < next_due) {
        return false;
      }
      pushed_mode = mode_value;
      return true;
    }
  };
}  // namespace mouse_mode
