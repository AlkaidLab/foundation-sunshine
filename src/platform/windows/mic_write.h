/**
 * @file src/platform/windows/mic_write.h
 * @brief Declarations for Windows microphone write functionality.
 */
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

#include "src/platform/common.h"

// Windows includes
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <windows.h>

namespace platf::audio {

  struct mic_redirect_test_result_t {
    bool success = false;
    std::string error_code;
    std::string backend;
    /** "tone" after a test sound was played; "live" when a stream owns the path and the route was reported. */
    std::string mode;
    /** Live mode: peak of the client microphone input since the last reader, 0..1. */
    double input_peak = 0.0;
    /** Live mode: milliseconds since the last client frame; -1 when none arrived. */
    std::int64_t input_active_ms = -1;
    /** Tone mode: seconds of audio the Windows capture endpoint delivered. */
    double heard_seconds = -1.0;
    /** Tone mode: 500 ms windows judged, and how many of them held the tone. */
    int windows_total = 0;
    int windows_good = 0;
    /** Tone mode: amplitude of the test tone found on the capture endpoint (0.18 was written). */
    double heard_amplitude = 0.0;
  };

  struct mic_redirect_status_t {
    std::string configured_backend;
    std::string active_backend;
    std::string fallback_reason;
    bool component_available = false;
    bool online = false;
    bool device_created = false;
    bool host_streaming = false;
    std::uint32_t generation = 0;
    std::uint32_t buffered_bytes = 0;
    std::uint32_t underruns = 0;
    std::uint32_t dropped_frames = 0;
    std::uint32_t submit_errors = 0;
    std::int32_t last_error = 0;
    std::string state = "absent";
    std::string error_code;
    /** Peak of the client microphone input since the previous status read, 0..1. */
    double input_peak = 0.0;
    /** Milliseconds since the last client microphone frame; -1 when none arrived. */
    std::int64_t input_active_ms = -1;
    /** Total client microphone frames received since the process started. */
    std::uint64_t input_frames = 0;
  };

  /**
   * @brief Write a short test tone through the configured virtual microphone.
   */
  mic_redirect_test_result_t
  test_mic_redirect();

  /** Runtime state consumed by the authenticated Web UI status endpoint. */
  mic_redirect_status_t
  mic_redirect_status();

  /** Update the selected backend after initialization or fallback. */
  void
  report_mic_redirect_backend(std::string active_backend, std::string fallback_reason = {});

  /**
   * Select and open the configured backend for a stream session; -1 when none can be used.
   * On success, capture_id names the endpoint to assign, or is empty for a backend that keeps the defaults.
   */
  int
  init_mic_redirect(std::wstring &capture_id, std::stop_token stop = {});

  /** Receive thread only: poll even on silent ticks and retry only the failed USB backend. */
  bool
  usbip_mic_needs_recovery() noexcept;

  /** Run one teardown or attach step. False requests a retry after backoff. */
  bool
  recover_usbip_mic(std::stop_token stop = {});

  /** Close the session's backend. Restore its defaults before allowing a UI test to start. */
  void
  release_mic_redirect(const std::function<void()> &restore_defaults);

  /** Write mono 48 kHz S16 PCM to the session's backend; see mic_write_wasapi_t::write_pcm for the result codes. */
  int
  write_mic_redirect_pcm(const std::int16_t *samples, std::size_t frame_count);

  /** Atomically reserve the redirect path for a UI test. */
  bool
  try_begin_mic_redirect_test();

  /** Release a redirect-path reservation obtained by try_begin_mic_redirect_test(). */
  void
  end_mic_redirect_test();

  // COM interface Release helper for safe_ptr
  template <typename T>
  inline void
  Release(T *p) {
    if (p) p->Release();
  }

  // COM interface smart pointer types
  using device_enum_t = util::safe_ptr<IMMDeviceEnumerator, Release<IMMDeviceEnumerator>>;
  using audio_client_t = util::safe_ptr<IAudioClient, Release<IAudioClient>>;

  // Forward declarations for types used in mic_write_wasapi_t
  enum class match_field_e {
    device_id,  ///< Match device_id
    device_friendly_name,  ///< Match endpoint friendly name
    adapter_friendly_name,  ///< Match adapter friendly name
    device_description,  ///< Match endpoint description
  };
  using match_fields_list_t = std::vector<std::pair<match_field_e, std::wstring>>;
  using matched_field_t = std::pair<match_field_e, std::wstring>;

  /**
   * @brief Windows WASAPI microphone write class for client mic redirection
   *
   * This class handles writing mixed client microphone PCM to virtual audio devices.
   */
  class mic_write_wasapi_t: public mic_t {
  public:
    mic_write_wasapi_t() = default;

    /** Clean up and release resources on the thread that initialized the writer. */
    ~mic_write_wasapi_t() override;

    // This class is not for sampling, only for writing
    capture_e
    sample(std::vector<float> &sample_out) override;

    /**
     * @brief Initialize the microphone write device
     * @param[out] capture_id VB-Cable recording endpoint to assign after successful initialization.
     * @param test_mode Require both VB-Cable endpoints and leave system defaults unchanged.
     * @return 0 on success, -1 on failure
     */
    int
    init(std::wstring &capture_id, bool test_mode = false);

    /**
     * @brief Write mono 48 kHz signed 16-bit PCM to the virtual audio device.
     * @param samples Pointer to the PCM samples.
     * @param frame_count Number of mono frames to write.
     * @return Number of bytes written, 0 when the current frame was dropped due to backpressure,
     *         -1 on a generic error, or -2 when the device was invalidated.
     */
    int
    write_pcm(const std::int16_t *samples, std::size_t frame_count);

    /**
     * @brief Write a short audible tone to the initialized render endpoint.
     * @return Number of bytes written, or -1 on error
     */
    int
    test_write();

  private:
    /**
     * @brief Select an alternative playback device if VB-Cable is the current default.
     * @return 0 if no switch was needed or the switch succeeded, -1 if no alternative could be selected.
     */
    int
    avoid_vb_cable_playback(const std::wstring &vb_output);

    /**
     * @brief Find device ID by matching criteria
     * @param match_list List of match criteria
     * @return Optional matched field if found
     */
    std::optional<matched_field_t>
    find_device_id(const match_fields_list_t &match_list);

    /**
     * @brief Find capture device ID by matching criteria
     * @param match_list List of match criteria
     * @return Optional matched field if found
     */
    std::optional<matched_field_t>
    find_capture_device_id(const match_fields_list_t &match_list);

    /**
     * @brief Find device in collection by matching criteria
     * @param collection Device collection to search
     * @param match_list List of match criteria
     * @return Optional matched field if found
     */
    std::optional<matched_field_t>
    find_device_in_collection(void *collection, const match_fields_list_t &match_list);

    /**
     * @brief Set default device for all roles
     * @param device_id Device ID to set as default
     */
    HRESULT
    set_default_device_all_roles(const std::wstring &device_id);

    // Member variables
    device_enum_t device_enum;
    audio_client_t audio_client;
    util::safe_ptr<IAudioRenderClient, Release<IAudioRenderClient>> audio_render;
    HANDLE mmcss_task_handle = nullptr;
    WAVEFORMATEX current_format = {};
    UINT32 buffer_frame_count = 0;
    std::vector<std::int16_t> pcm_output_buffer;
  };
}  // namespace platf::audio
