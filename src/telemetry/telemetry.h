/**
 * @file src/telemetry/telemetry.h
 * @brief Telemetry v1 in the host: one sender for the host's own events and the events of the Panel and the Web UI.
 *
 * What is counted, where it goes and what is never sent is documented for people in docs/privacy_telemetry.md; the wire contract is
 * docs/privacy_telemetry.md. All calls are no-ops until start() ran and while the matching consent is off, never block a streaming
 * thread and never throw.
 *
 * Reuse by the crash reporter (feat/telemetry-crash): install_id(), errors_enabled(), endpoint(), post_to() and the config key names below.
 */
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "events.h"
#include <source_location>

#include "error_report.h"
#include "hooks.h"
#include "stream_stats.h"

namespace telemetry {

  /** The config keys of the two choices (the same ones the Web UI and the Panel save): usage statistics, error reports. Both on unless the person said off. */
  inline constexpr std::string_view CONFIG_KEY_USAGE = "telemetry_consent";
  inline constexpr std::string_view CONFIG_KEY_ERRORS = "telemetry_errors";
  /** Overrides the endpoint (tests point it at a local mock); default https://api.alkaidlab.com. */
  inline constexpr std::string_view CONFIG_KEY_ENDPOINT = "telemetry_endpoint";
  inline constexpr std::string_view DEFAULT_ENDPOINT = "https://api.alkaidlab.com";

  /** Read the consent, open <config dir>/telemetry, start the sender thread and the log tally. Safe to call once; later calls do nothing. */
  void start();
  /** app_exit, flush to disk (no network wait), stop the thread. */
  void stop();
  bool active();

  /** The host reached the point where clients are served: app_start and the startup event. */
  void host_ready();

  /** Emit one event of the host (product "host"). */
  void emit(kind_e kind, std::string_view name, const nlohmann::json &props = nlohmann::json::object());
  void feature_used(std::string_view feature);

  /** The two choices may have changed (the config was saved): read them again and drop what the off kinds had waiting. */
  void consent_changed();
  /** Report the allow-listed settings that differ between two config snapshots as setting_changed. */
  void settings_changed(const std::map<std::string, std::string> &before, const std::map<std::string, std::string> &after);

  bool usage_enabled();
  bool errors_enabled();
  /** {install_id, session_id, endpoint, usage, errors}; nullopt while both choices are off (GET /api/telemetry/identity answers 403 then). */
  std::optional<nlohmann::json> identity();
  /** The install id, empty while both choices are off. */
  std::string install_id();
  /** The endpoint base, e.g. https://api.alkaidlab.com. */
  std::string endpoint();
  /** The two choices, the endpoint and the sender's counters (GET /api/telemetry/status). */
  nlohmann::json status();
  /** The events waiting in memory for the next batch, exactly as they would be sent (GET /api/telemetry/preview). */
  nlohmann::json preview();
  /** The Panel and the Web UI hand their events to the host (POST /api/telemetry/events): shaped against the page allow-list, consent applied, sent by this sender. -> events kept. */
  std::size_t ingest(std::string_view product, std::string_view version, const nlohmann::json &events, ingest_report_t *report = nullptr);
  /** One blocking POST to `endpoint() + path` (for /v1/crash). -> HTTP status, 0 when nothing answered. Never call from a streaming thread. */
  int post_to(std::string_view path, std::string_view content_type, const std::string &body);

  // ---- errors and the user's last actions ----
  /** Remember an action or a state change of the user (page, button or tile id, setting key and value class, stream start, device): a bounded ring that is attached to every error report. No free text. */
  void
  crumb(crumb_e kind, std::string_view id);
  /** An error with its place (the caller's source location) and, when `with_stack`, the stack of the calling thread. Rate-limited per fingerprint; follows the error-reports choice. */
  void
  report_error(std::string_view code, std::string_view severity = "error", bool with_stack = false, const std::source_location &where = std::source_location::current());

  // ---- streams (called from the stream code) ----
  struct stream_info_t {
    std::uint32_t session_id = 0;
    std::string client_uuid;  ///< only used to see a reconnect; never sent
    std::string client_family;
    std::string client_os;
    int video_format = -1;
    int width = 0;
    int height = 0;
    int fps = 0;
    bool hdr = false;
    bool mic = false;
    bool host_audio = false;
    bool vdd = false;
    std::string app_name;  ///< only classified (desktop|bigscreen|sparxie|steam|other); the name is never sent
    std::string app_cmd;
    bool sparxie_app = false;  ///< the apps.json entry has a sparxie block (sparxie_app_of_apps)
    std::string sparxie_game;  ///< its game as a catalogue id; empty for any other app
    std::string encoder;  ///< the encoder family (nvenc, quicksync, amdvce, vaapi, videotoolbox, software); lower-case word
    std::string capture_backend;  ///< the configured capture method (wgc, ddx, dxgi, ...), "auto" when none is configured
    remote::path_e network_path = remote::path_e::unknown;
    bool altp = false;  ///< the session runs over ALTP (no such flag on this branch line yet: the stream code passes false)
  };
  void stream_started(const stream_info_t &info);
  void video_peer_changed(std::uint32_t session_id) noexcept;
  /** `clip_offer` and `clip_flow` are the clipboard words of the session (clipboard_bridge::offer_name and none | ok | dropped); empty leaves them out. */
  void stream_ended(std::uint32_t session_id, std::string_view stop_reason, std::string_view clip_offer = {}, std::string_view clip_flow = {});
  /** The host's encoder family now (video::active_encoder_name), asked for by the sender for a stream that began before the encoder was known. Set once after start(). */
  void set_encoder_resolver(std::function<std::string()> resolver);
  /** A stage of a stream start took `ms` (reported only when slow), a start failed at `stage` with a stable error code, a driver operation failed. All fixed words; no text. */
  void stream_stage(std::string_view stage, std::int64_t ms);
  void stream_failed(std::string_view stage, std::string_view code);
  void driver_failed(std::string_view driver, std::string_view op, std::string_view code = {});
  void frame_encoded(std::uint32_t session_id) noexcept;
  void encode_ms(std::uint32_t session_id, double ms) noexcept;
  void capture_ms(std::uint32_t session_id, double ms) noexcept;
  void
  record_sample(std::uint32_t session_id, hooks::metric_e metric, double ms) noexcept;
  void
  record_count(std::uint32_t session_id, hooks::counter_e counter, std::uint64_t n) noexcept;
  void
  record_frame_done(std::uint32_t session_id, std::int64_t steady_ns) noexcept;
  /** What the host knows about the live sessions (loss, round trip, bitrate), read once per tick by the sender thread. */
  void set_session_probe(std::function<std::vector<session_probe_t>()> probe);

}  // namespace telemetry
