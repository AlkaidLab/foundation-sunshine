/**
 * @file src/platform/linux/mic_status.h
 * @brief Runtime state of the Linux client-microphone redirect.
 *
 * The Windows backend answers this through `mic_write.h`; Linux has no USB/IP
 * transport but the same session state matters to the panel, the doctor and the
 * HTTP status endpoint, so the PulseAudio null-sink backend publishes the subset
 * of fields it can actually know.
 */
#pragma once

#include <cstdint>
#include <string>

namespace platf {
  struct linux_mic_redirect_status_t {
    std::string configured_backend;
    std::string active_backend;
    std::string fallback_reason;
    bool component_available { false };
    bool online { false };
    bool device_created { false };
    bool host_streaming { false };
    std::uint32_t buffered_frames { 0 };
    std::uint32_t buffered_capacity { 0 };
    std::uint64_t input_frames { 0 };
    std::uint32_t dropped_frames { 0 };
    std::int32_t last_error { 0 };
    /** Milliseconds since the last client frame, -1 when none arrived. */
    std::int64_t input_active_ms { -1 };
    /** absent, disabled, active, error */
    std::string state { "absent" };
    std::string error_code;
  };

  /**
   * @brief Session word for the panel and the doctor.
   *
   * error wins over everything (a broken backend must not look merely absent),
   * then the explicit "disabled" configuration, then a created device.
   */
  inline const char *
  linux_mic_state_word(bool configured_disabled, bool device_created, bool has_error) {
    if (has_error) {
      return "error";
    }
    if (configured_disabled) {
      return "disabled";
    }
    if (device_created) {
      return "active";
    }
    return "absent";
  }

  /**
   * @brief Snapshot of the current redirect session.
   *
   * Safe to call from request threads: it copies the backend's published state
   * and never touches pa_simple, the queue or the mixer.
   */
  linux_mic_redirect_status_t
  linux_mic_redirect_status();
}  // namespace platf
