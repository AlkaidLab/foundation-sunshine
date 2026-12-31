#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace tray_state {

  using change_sink_t = std::function<void()>;

  inline constexpr std::uint32_t protocol_version = 1;

  enum class status_e {
    idle,
    streaming,
    paused
  };

  struct vdd_state_t {
    bool active = false;
    bool keep_enabled = false;
    bool headless_create_enabled = false;
    bool cooldown = false;
    bool awaiting_confirmation = false;
    std::uint64_t confirmation_operation_id = 0;
  };

  struct notification_t {
    std::uint64_t id = 0;
    bool active = false;
    std::string title;
    std::string message;
    std::string icon;
    std::string action;
  };

  struct operation_t {
    std::uint64_t id = 0;
    std::string action;
    std::string state;
    std::string message;
    std::string error;
  };

  struct client_session_t {
    std::uint32_t id = 0;
    std::string client_name;
    bool highly_suspected_unknown_client = false;
  };

  struct touch_keyboard_t {
    bool enabled = false;
    std::uint32_t session_id = 0;
    bool operator==(const touch_keyboard_t &) const = default;
  };

  /// The launch splash the GUI agent draws (src/launch_splash). `id` stays after the launch ends, with active false, so the agent closes the splash of that id.
  struct launch_t {
    std::string id;
    bool active = false;
    std::string kind = "launch";
    std::string app_id;
    std::string app_name;
    std::string art;  ///< a picture file the agent may read for the backdrop, or empty
    std::string stage = "starting";
    std::string notice;
    std::string display;  ///< the Windows display the stream captures (\\.\DISPLAYn), or empty for the primary one
    bool display_ready = true;  ///< false while the display is being set up: the agent readies its window and does not show it yet
    std::vector<std::uint32_t> pids;
    std::int64_t started_at_ms = 0;
    std::int64_t deadline_ms = 0;
  };

  struct state_t {
    status_e status = status_e::idle;
    std::string icon = "default";
    std::string tooltip = "Sunshine";
    std::string app_name;
    bool pairing_pending = false;
    std::string pairing_client_name;
    vdd_state_t vdd;
    notification_t notification;
    operation_t operation;
    launch_t launch;
    std::vector<client_session_t> sessions;
    std::optional<touch_keyboard_t> touch_keyboard;
    std::uint64_t revision = 0;
    std::int64_t updated_at_ms = 0;
    // Auto-end can leave a resumable app even when the status reads idle.
    bool retained_app = false;
    // The paused layout can outlive its app. Identify the pause by its revision.
    std::optional<std::uint64_t> paused_layout;

    bool
    can_end_stream() const {
      return retained_app || paused_layout.has_value() || status == status_e::streaming || status == status_e::paused;
    }
  };

  state_t
  get();

  bool
  has_sessions();

  void
  set_change_sink(change_sink_t sink);

  void
  set_idle(const std::string &last_app_name = {}, bool retained_app = false);

  void
  set_streaming(const std::string &app_name);

  void
  set_paused(const std::string &app_name);

  void
  restore_after_cancel(const std::function<void()> &request_restore);

  void
  set_pairing_required(const std::string &client_name);

  void
  clear_pairing_required();

  enum class notification_policy_e { replace, when_streaming_and_free };

  /// Returns zero if the policy defers the notification.
  std::uint64_t
  set_notification(const std::string &title, const std::string &message, const std::string &icon = "default",
                   const std::string &action = {}, notification_policy_e policy = notification_policy_e::replace);

  void
  clear_notification();

  void
  clear_notification_if(std::uint64_t notification_id);

  bool
  acknowledge_notification(std::uint64_t notification_id);

  void
  set_vdd_state(bool active, bool keep_enabled, bool headless_create_enabled, bool cooldown);

  void
  set_vdd_confirmation(bool awaiting_confirmation, std::uint64_t operation_id = 0);

  void
  add_session(
    std::uint32_t session_id,
    const std::string &client_name,
    bool highly_suspected_unknown_client = false
  );

  void
  remove_session(std::uint32_t session_id);

  void
  clear_sessions();

  /// The GUI applies this preference only in the matching desktop session.
  void
  set_touch_keyboard(std::optional<touch_keyboard_t> preference);

  /// Publishes the state of the launch splash. Nothing is published (no revision, no event) when it equals the one already there.
  void
  set_launch(launch_t launch);

  std::uint64_t
  begin_operation(const std::string &action);

  void
  complete_operation(std::uint64_t operation_id, bool success, const std::string &message = {}, const std::string &error = {});

  nlohmann::json
  to_json();

}  // namespace tray_state
