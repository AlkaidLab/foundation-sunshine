/**
 * @file src/video_probe.h
 * @brief Platform-independent encoder probe policies.
 */
#pragma once

#include <algorithm>
#include <span>
#include <string>
#include <string_view>

namespace video {

  constexpr bool
  supports_ref_frame_invalidation(std::string_view encoder_name, bool encoder_supports_rfi, int amd_ltr_frames) {
    // Native AMF recovers with a reference frame only when it has an LTR slot.
    return encoder_supports_rfi && (encoder_name != "amdvce" || amd_ltr_frames > 0);
  }

  inline std::string
  select_encoder_probe_display(
    const std::string &configured_display,
    std::span<const std::string> capture_ready_displays) {
    if (std::ranges::find(capture_ready_displays, configured_display) != capture_ready_displays.end()) {
      return configured_display;
    }

    // An empty display preserves backend auto-selection, including adapter
    // filtering, display wake-up retries, and scanning subsequent outputs.
    return {};
  }

}  // namespace video
