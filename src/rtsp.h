/**
 * @file src/rtsp.h
 * @brief Declarations for RTSP streaming.
 */
#pragma once

#include <chrono>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include <boost/function.hpp>
#include <boost/process/v1.hpp>

#include "crypto.h"
#include "display_device/physical_screen_mode.h"
#include "hdr/client_display_capabilities.h"
#include "image_enhancement/config.h"
#include "launch_session_manager.h"
#include "rtsp_limits.h"
#include "streaming/stream_lifecycle.h"
#include "src/platform/frame_contract.h"

namespace stream::session {
  enum class stop_reason_e : int;
}
namespace spatial_transport {
  struct LiveSession;
}

#ifdef _WIN32
namespace usb_stream_tunnel {
  class video_channel;
}
#endif

namespace rtsp_stream {
  constexpr auto RTSP_SETUP_PORT = 21;

  struct synthetic_hdr_config_t {
    bool enabled { false };
    int contrast { 0 };
    int saturation { 0 };
    int middle_gray { 50 };
    int peak_nits { 1000 };
  };

  /** Per-app SDR neural-enhancement (DLSS NR) parameters. */
  struct dlssnr_config_t {
    bool enabled { false };
    int style { 0 };
    int motion_quality { 0 };  // 0 = zero motion, 1..3 = optical-flow quality tiers
    float intensity { 1.0f };
    float local_tone_strength { 1.0f };
    float local_structure_strength { 1.0f };
    float skin_structure_strength { 0.0f };
    bool auto_mask { false };
    bool ui_correction { false };
  };

  struct launch_session_t {
    uint32_t id;

    crypto::aes_t gcm_key;
    crypto::aes_t iv;

    std::string av_ping_payload;
    uint32_t control_connect_data;
    std::string client_cert_uuid;
    std::string rtsp_peer_address;
    bool highly_suspected_unknown_client {false};

    boost::process::v1::environment env;

    // Shared with the active stream after RTSP allocation; released on failure/expiry.
    std::shared_ptr<void> nvidia_vsync_lease;
    std::shared_ptr<void> touch_keyboard_lease;
    streaming::stream_lifecycle_t::lease_t display_lease;
    std::uint64_t app_run_id {};
    std::chrono::steady_clock::time_point handshake_deadline { std::chrono::steady_clock::time_point::max() };
    std::shared_ptr<std::atomic_bool> privacy_lease;
    // One per launch, even when the same client reconnects. Deferred display
    // requests observe this weakly across the RTSP handoff to the video stream.
    std::shared_ptr<std::atomic_bool> display_request_alive = std::make_shared<std::atomic_bool>(true);

    bool host_audio;
    std::string unique_id;
    std::string client_name;
    int width;
    int height;
    int fps;
    int gcmap;
    int appid;
    int surround_info;
    std::string surround_params;
    bool continuous_audio;
    bool enable_hdr;
    bool enable_sops;
    bool enable_mic { false };
    bool use_vdd;
    display_device::physical_screen_mode_e physical_screen_mode { display_device::physical_screen_mode_e::follow_host };
    int custom_screen_mode;

    // Client-declared intent to use the on-screen touch keyboard during the
    // session.  Tri-state: -1 undeclared (fall back to the per-client server
    // profile), 0 explicitly off and 1 explicitly on. The GUI applies the
    // preference when it runs in the same Windows session as the capture.
    int touch_keyboard { -1 };
    // The client's product family is a touch device (VoidLink runs on phones and tablets). It only answers the
    // application's question "is this a touch client" (SUNSHINE_CLIENT_TOUCH) when touch_keyboard is undeclared;
    // it never switches the touch keyboard registry group on.
    bool touch_family { false };

    // When this launch session was made (the /launch or /resume request), and when the last RTSP step on it ended.
    // The RTSP handler logs the time of every step against these two, so a slow connect shows which step took it.
    std::chrono::steady_clock::time_point created { std::chrono::steady_clock::now() };
    std::chrono::steady_clock::time_point last_rtsp_step { std::chrono::steady_clock::now() };
    // Client-declared controller emulation type for this session (Sunshine
    // protocol extension carried on the /launch and /resume query string).
    // Empty = undeclared: the host-side selection chain applies as before.
    // One of: auto, x360, ds4, ds5.
    std::string client_gamepad;
    hdr::client_display_capabilities_t reported_hdr_capabilities;
    hdr::client_display_capabilities_t hdr_capabilities;
    hdr::target_source_e hdr_target_source { hdr::target_source_e::safe_defaults };
    synthetic_hdr_config_t synthetic_hdr;
    boost::shared_ptr<const image_enhancement::backend_use_t> hdr_backend;
    dlssnr_config_t dlssnr_params;
    int dlssnr_scale_percent { 100 };
    boost::shared_ptr<const image_enhancement::backend_use_t> dlssnr_backend;

    // Resolved frame-pipeline policy for this session, published by RTSP SETUP
    // so display preparation consumes the same decision as the capture/encode
    // side. Unresolved (false) sessions keep the legacy raw-flag behavior.
    platf::frame_pipeline_policy_t frame_pipeline_policy;
    bool frame_pipeline_policy_resolved { false };

    void
    set_hdr_target(const hdr::client_display_capabilities_t &capabilities, hdr::target_source_e source);

    void
    sync_hdr_environment();

    std::optional<crypto::cipher::gcm_t> rtsp_cipher;
    std::string rtsp_url_scheme;
    uint32_t rtsp_iv_counter;

    // 跟踪已设置的流类型
    bool setup_video { false };
    bool setup_audio { false };
    bool setup_control { false };
    bool setup_mic { false };
    bool control_only { false };
    bool endpoint_auto_refresh { false };

    // GameStream 的 RTSP 请求可能分别使用独立 TCP 连接，
    // 但一个启动票据最多只能创建一个串流会话。
    bool stream_session_started { false };
    std::string stream_announce_payload;
    /// One-shot dynamic HDR negotiation result (hdr::to_wire value and
    /// fallback reason name, empty when none), echoed in the first ANNOUNCE
    /// 200 response and its idempotent retries alike.
    int negotiated_dynamic_hdr_format { 0 };
    std::string negotiated_dynamic_hdr_fallback;
    bool mat_live_described { false };
    bool mat_live_selected { false };
    std::shared_ptr<spatial_transport::LiveSession> mat_live;
#ifdef _WIN32
    std::shared_ptr<usb_stream_tunnel::video_channel> direct_usb_video;
#endif
  };

  launch_ticket_register_e
  launch_session_raise(std::shared_ptr<launch_session_t> launch_session);

  /**
   * @brief Track an NVHTTP launch while it prepares the display and publishes its RTSP ticket.
   */
  class launch_preparation_guard_t {
  public:
    launch_preparation_guard_t();
    explicit operator bool() const { return admitted_; }
    bool has_display() const { return static_cast<bool>(existing_); }
    void attach_display(launch_session_t &session) const;
    ~launch_preparation_guard_t() noexcept;

    launch_preparation_guard_t(const launch_preparation_guard_t &) = delete;
    launch_preparation_guard_t &
    operator=(const launch_preparation_guard_t &) = delete;

  private:
    bool admitted_;
    streaming::stream_lifecycle_t::lease_t existing_;
  };

  /**
   * @brief Clear state for the specified launch session.
   * @param launch_session_id The ID of the session to clear.
   */
  void
  launch_session_clear(uint32_t launch_session_id);

  /**
   * @brief Get the number of active sessions.
   * @return Count of active sessions.
   */
  int
  session_count();

  /**
   * @brief Get the number of bounded launch tickets awaiting RTSP activation.
   */
  int
  pending_session_count();

  /**
   * @brief Check whether a launch, handshake, active stream or its cleanup owns the display.
   */
  bool
  session_starting_or_active();

  // Only the sole, ready, physical stream may manage an auxiliary VDD.
  std::optional<std::string>
  auxiliary_vdd_capture(std::uint64_t requester);

  // Close admission before any shutdown display restoration.
  void begin_shutdown();

  /**
   * @brief Terminates all streaming sessions on the RTSP execution context.
   * @param reason Reason recorded for sessions that are still running.
   * @param completion Called after the termination attempt finishes.
   */
  void
  terminate_sessions_async(stream::session::stop_reason_e reason, boost::function<void()> completion);

  /// Revoke pending tickets and stop only sessions authenticated as this client.
  void terminate_client_sessions(const std::string &uuid);

  /**
   * @brief Terminates streaming sessions asynchronously when a predicate is still true.
   * @param reason Reason recorded for sessions that are still running.
   * @param predicate Checked on the RTSP execution context before clearing sessions.
   * @param completion Called with true when clearing started, or false when skipped.
   */
  void
  terminate_sessions_async_if(
    stream::session::stop_reason_e reason,
    boost::function<bool()> predicate,
    boost::function<void(bool)> completion);

  /**
   * @brief Runs the RTSP server loop.
   */
  void start();

  // Call after start() returns and the host has attempted desktop recovery.
  void join_cleanup();
}  // namespace rtsp_stream
