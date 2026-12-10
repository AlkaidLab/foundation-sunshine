/**
 * @file src/streaming/mouse_mode_protocol.h
 * @brief Sunshine mouse-mode hint control payload shared by host paths and tests.
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace streaming::mouse_mode_protocol {
  constexpr std::uint16_t control_type = 0x550F;
  // The same bit is used in both SDP directions; the version attribute confirms v1.
  constexpr std::uint32_t feature_flag = 0x10000u;

  constexpr std::string_view host_attribute = "x-ss-general.mouseModeHintVersion";
  constexpr std::string_view client_attribute = "x-ml-general.mouseModeHintVersion";
  constexpr std::string_view sdp_version = "1";
  constexpr std::uint8_t wire_version = 1;
  constexpr std::size_t wire_size = 4;

  enum class mode_e : std::uint8_t {
    absolute = 0,
    relative = 1,
  };

  enum class reason_e : std::uint8_t {
    desktop = 0,
    fullscreen = 1,
    cursor_hidden = 2,
    cursor_clipped = 3,
  };

  struct hint_t {
    mode_e mode { mode_e::absolute };
    reason_e reason { reason_e::desktop };

    friend bool
    operator==(const hint_t &, const hint_t &) = default;
  };

  inline constexpr bool
  should_advertise(bool mouse_enabled, bool detector_available) noexcept {
    return mouse_enabled && detector_available;
  }

  inline constexpr bool
  client_opted_in(int control_protocol_type, std::uint32_t ml_feature_flags, std::string_view version) noexcept {
    return control_protocol_type == 13 && (ml_feature_flags & feature_flag) != 0u && version == sdp_version;
  }

  inline constexpr std::array<std::uint8_t, wire_size>
  encode_hint(mode_e mode, reason_e reason) noexcept {
    // 0x550F v1: version:u8, mode:u8, reason:u8, reserved:u8.
    return {
      wire_version,
      static_cast<std::uint8_t>(mode),
      static_cast<std::uint8_t>(reason),
      0,
    };
  }

  inline constexpr bool
  decode_hint(std::string_view payload, hint_t &out) noexcept {
    if (payload.size() != wire_size) {
      return false;
    }
    const auto version = static_cast<std::uint8_t>(payload[0]);
    const auto mode = static_cast<std::uint8_t>(payload[1]);
    const auto reason = static_cast<std::uint8_t>(payload[2]);
    const auto reserved = static_cast<std::uint8_t>(payload[3]);
    if (version != wire_version || mode > static_cast<std::uint8_t>(mode_e::relative) ||
        reason > static_cast<std::uint8_t>(reason_e::cursor_clipped) || reserved != 0) {
      return false;
    }
    out.mode = static_cast<mode_e>(mode);
    out.reason = static_cast<reason_e>(reason);
    return true;
  }

  inline constexpr std::string_view
  mode_name(mode_e mode) noexcept {
    return mode == mode_e::relative ? "relative" : "absolute";
  }

  inline constexpr std::string_view
  reason_name(reason_e reason) noexcept {
    switch (reason) {
      case reason_e::fullscreen:
        return "fullscreen";
      case reason_e::cursor_hidden:
        return "cursor_hidden";
      case reason_e::cursor_clipped:
        return "cursor_clipped";
      case reason_e::desktop:
      default:
        return "desktop";
    }
  }
}  // namespace streaming::mouse_mode_protocol
