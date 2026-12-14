#include "tray_http.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "src/client_fingerprint.h"
#include "src/config.h"
#include "src/display_device/display_device.h"
#include "src/display_device/session.h"
#include "src/tray/system_tray_i18n.h"
#include "src/display_device/vdd_utils.h"
#include "src/entry_handler.h"
#include "src/globals.h"
#include "src/http_util.h"
#include "src/launch_splash/launch_splash.h"
#include "src/logging.h"
#include "src/platform/common.h"
#ifdef _WIN32
  #include "src/platform/run_command.h"
#endif
#include "src/process.h"
#include "src/thread_pool.h"
#include "tray_state.h"

namespace tray_http {
  using namespace std::literals;

  namespace {
    std::atomic<bool> tray_vdd_action_cooldown { false };
    std::atomic<bool> tray_vdd_action_running { false };
    std::atomic<std::uint64_t> tray_vdd_confirmation_operation_id { 0 };
    std::uint64_t tray_vdd_confirmation_token {};  // Protected by tray_action_mutex.
    std::atomic<bool> tray_app_termination_running { false };
    enum class tray_lifecycle_action_e : std::uint8_t {
      none,
      restart,
      shutdown,
    };
    std::atomic<tray_lifecycle_action_e> tray_lifecycle_action { tray_lifecycle_action_e::none };
    std::mutex tray_action_mutex;

    thread_pool_util::ThreadPool &
    tray_action_executor() {
      static thread_pool_util::ThreadPool executor { 1 };
      return executor;
    }

    struct tray_subscriber_t {
      resp_https_t response;
      std::atomic_bool alive { true };
      std::mutex send_mutex;
      bool launch_splash_ack = false;  ///< the subscriber answers launch_splash_shown, so the host waits for it before starting an app
    };

    std::mutex tray_subscribers_mutex;
    std::vector<std::shared_ptr<tray_subscriber_t>> tray_subscribers;
    std::atomic_bool tray_keepalive_started { false };

    std::string
    tray_state_event() {
      return "event: tray-state\ndata: " + tray_state::to_json().dump() + "\n\n";
    }

    void
    send_tray_event(const std::shared_ptr<tray_subscriber_t> &subscriber, const std::string &event) {
      if (!subscriber->alive.load(std::memory_order_acquire)) {
        return;
      }
      try {
        std::lock_guard lock { subscriber->send_mutex };
        if (!subscriber->alive.load(std::memory_order_acquire)) {
          return;
        }
        *subscriber->response << event;
        subscriber->response->send([subscriber](const web::error_code &error) {
          if (error) {
            subscriber->alive.store(false, std::memory_order_release);
          }
        });
      }
      catch (const std::exception &e) {
        BOOST_LOG(debug) << "tray SSE write failed: "sv << e.what();
        subscriber->alive.store(false, std::memory_order_release);
      }
    }

    void
    publish_tray_event(const std::string &event) {
      std::vector<std::shared_ptr<tray_subscriber_t>> subscribers;
      {
        std::lock_guard lock { tray_subscribers_mutex };
        tray_subscribers.erase(
          std::remove_if(tray_subscribers.begin(), tray_subscribers.end(), [](const auto &subscriber) {
            return !subscriber->alive.load(std::memory_order_acquire);
          }),
          tray_subscribers.end());
        subscribers = tray_subscribers;
      }
      for (const auto &subscriber : subscribers) {
        send_tray_event(subscriber, event);
      }
    }

    void
    publish_tray_state() {
      publish_tray_event(tray_state_event());
    }

    void
    schedule_tray_keepalive() {
      task_pool.pushDelayed([]() {
        publish_tray_event(": tray-keepalive\n\n");
        schedule_tray_keepalive();
      },
        30s);
    }

    web::CaseInsensitiveMultimap
    json_response_headers() {
      web::CaseInsensitiveMultimap headers;
      headers.emplace("Content-Type", "application/json");
      headers.emplace("X-Frame-Options", "DENY");
      headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
      return headers;
    }

    void
    send_json(resp_https_t response, const nlohmann::json &body) {
      auto headers = json_response_headers();
      response->write(body.dump(), headers);
    }

    template <typename Callback>
    void
    send_json(resp_https_t response, const nlohmann::json &body, Callback &&callback) {
      auto headers = json_response_headers();
      response->write(body.dump(), headers);
      response->send(std::forward<Callback>(callback));
    }

    void
    send_bad_request(resp_https_t response, const std::string &error) {
      auto headers = json_response_headers();
      response->write(web::StatusCode::bad_request, nlohmann::json {
                                                                         { "status", false },
                                                                         { "error", error },
                                                                       }
                                                                         .dump(),
        headers);
    }

    bool
    check_json_content_type(resp_https_t response, req_https_t request) {
      const auto request_content_type = request->header.find("content-type");
      if (request_content_type == request->header.end()) {
        send_bad_request(std::move(response), "Content type not provided");
        return false;
      }

      if (!http_util::content_type_matches(request_content_type->second, "application/json")) {
        send_bad_request(std::move(response), "Content type mismatch");
        return false;
      }

      return true;
    }

    nlohmann::json
    action_success(const std::string_view message, const std::optional<std::uint64_t> operation_id = std::nullopt) {
      nlohmann::json result {
        { "status", true },
        { "message", message },
      };
      if (operation_id) {
        result["operation_id"] = *operation_id;
      }
      return result;
    }

    nlohmann::json
    action_error(const std::string_view error) {
      return {
        { "status", false },
        { "error", error },
      };
    }

    std::optional<std::string_view>
    vdd_prerequisite_error() {
      const auto status = display_device::vdd_utils::get_vdd_status();
      switch (display_device::vdd_utils::classify_vdd_prerequisite(status)) {
        case display_device::vdd_utils::vdd_prerequisite_e::usable:
          return std::nullopt;
        case display_device::vdd_utils::vdd_prerequisite_e::unavailable:
          return "VDD_DRIVER_UNAVAILABLE: repair ZakoVDD from the Sunshine desktop VDD settings first";
        case display_device::vdd_utils::vdd_prerequisite_e::not_installed:
          return "VDD_DRIVER_NOT_INSTALLED: install ZakoVDD from the Sunshine desktop VDD settings first";
      }
      return std::nullopt;
    }

    bool
    tray_vdd_active() {
      return !display_device::find_device_by_friendlyname(ZAKO_NAME).empty();
    }

    void
    update_tray_vdd_state() {
      tray_state::set_vdd_state(
        tray_vdd_active(),
        config::video.vdd_keep_enabled,
        config::video.vdd_headless_create_enabled,
        tray_vdd_action_running.load() || tray_vdd_action_cooldown.load());
    }

    void
    finish_tray_vdd_action(const std::uint64_t operation_id, bool success, std::string_view error) {
      tray_vdd_action_cooldown = true;
      tray_vdd_action_running = false;
      update_tray_vdd_state();

      if (!success) {
        tray_state::set_notification("Virtual display", std::string { error }, "default");
      }
      tray_state::complete_operation(
        operation_id,
        success,
        success ? "Virtual display action completed" : "",
        success ? "" : std::string { error });

      task_pool.pushDelayed([]() {
        tray_vdd_action_cooldown = false;
        update_tray_vdd_state();
      },
        10s);
    }

    void
    schedule_vdd_confirmation_timeout(std::uint64_t operation_id);

    bool
    dispatch_tray_vdd_action(bool create, const std::uint64_t operation_id,
      std::optional<std::uint64_t> token = std::nullopt) {
      try {
        tray_action_executor().push([create, operation_id, token]() {
          const auto action_name = create ? "create"sv : "close"sv;
          BOOST_LOG(info) << (create ? "Creating"sv : "Closing"sv) << " VDD from GUI tray"sv;

          try {
            auto &display = display_device::session_t::get();
            const auto created = create ? display.create_tray_vdd() : 0;
            if (!create) {
              const auto result = display.close_tray_vdd(token);
              if (result == display_device::vdd_close_e::retry) {
                task_pool.pushDelayed([operation_id, token] {
                  if (!dispatch_tray_vdd_action(false, operation_id, token)) {
                    finish_tray_vdd_action(operation_id, false, "Failed to retry virtual display rollback"sv);
                  }
                }, 1s);
                return;
              }
              finish_tray_vdd_action(operation_id, result == display_device::vdd_close_e::closed, "Failed to close virtual display"sv);
            }
            else if (created) {
              {
                std::lock_guard lock { tray_action_mutex };
                tray_vdd_confirmation_token = created;
                tray_vdd_confirmation_operation_id = operation_id;
                tray_state::set_vdd_confirmation(true, operation_id);
                tray_vdd_action_running = false;
              }
              update_tray_vdd_state();
              tray_state::complete_operation(operation_id, true, "Virtual display created; awaiting confirmation");
              schedule_vdd_confirmation_timeout(operation_id);
            }
            else {
              finish_tray_vdd_action(operation_id, false, "Failed to create virtual display"sv);
            }
          }
          catch (const std::exception &e) {
            BOOST_LOG(error) << "VDD "sv << action_name << " action failed: "sv << e.what();
            finish_tray_vdd_action(operation_id, false, create ? "Failed to create virtual display"sv : "Failed to close virtual display"sv);
          }
        });
        return true;
      }
      catch (const std::exception &e) {
        BOOST_LOG(error) << "Failed to dispatch VDD action: "sv << e.what();
        return false;
      }
    }

    void
    schedule_vdd_confirmation_timeout(const std::uint64_t operation_id) {
      task_pool.pushDelayed([operation_id]() {
        std::unique_lock lock { tray_action_mutex };
        auto expected_operation_id = operation_id;
        if (!tray_vdd_confirmation_operation_id.compare_exchange_strong(expected_operation_id, 0)) {
          return;
        }

        tray_state::set_vdd_confirmation(false);
        const auto token = tray_vdd_confirmation_token;
        tray_vdd_action_running = true;
        lock.unlock();
        update_tray_vdd_state();
        if (!dispatch_tray_vdd_action(false, operation_id, token)) {
          tray_vdd_action_running = false;
          update_tray_vdd_state();
        }
      },
        20s);
    }

    bool
    dispatch_app_termination(const std::uint64_t operation_id) {
      try {
        tray_action_executor().push([operation_id]() {
          BOOST_LOG(info) << "Clearing cache by terminating application from GUI tray"sv;
          bool success = true;
          std::string operation_error;
          try {
            proc::proc.terminate();
          }
          catch (const std::exception &e) {
            BOOST_LOG(error) << "Application termination failed: "sv << e.what();
            tray_state::set_notification("Sunshine", "Failed to terminate the running application", "default");
            success = false;
            operation_error = "Failed to terminate the running application";
          }
          tray_app_termination_running = false;
          tray_state::complete_operation(operation_id, success, success ? "Application terminated" : "", operation_error);
        });
        return true;
      }
      catch (const std::exception &e) {
        BOOST_LOG(error) << "Failed to dispatch application termination: "sv << e.what();
        return false;
      }
    }

#ifdef _WIN32
    /**
     * @brief Opens the big screen (Foundation Desktop) in the user's session, as the tray's own "open desktop" item does.
     * @details The same command as the Big Screen app entry and the Desktop app's open-after-connect switch: a panel that is running focuses the window it has, a second window is never opened.
     * @return The reason it could not be opened (the panel is not installed, no user is signed in), or nothing.
     */
    std::optional<std::string>
    open_big_screen() {
      boost::filesystem::path working_dir;
      std::error_code ec;
      auto child = platf::run_command(false, false, "assets/gui/sunshine-gui.exe --desktop"s, working_dir, boost::this_process::environment(), nullptr, ec, nullptr);
      if (ec) {
        BOOST_LOG(warning) << "Couldn't open the big screen: "sv << ec.message();
        return "Foundation Desktop could not be started: " + ec.message();
      }
      child.detach();
      return std::nullopt;
    }
#endif

    nlohmann::json
    run_tray_action(
      const std::string &action,
      const std::optional<bool> enabled,
      const std::optional<std::uint64_t> notification_id,
      const std::optional<std::uint64_t> operation_id) {
      std::unique_lock lock { tray_action_mutex };

      const auto start_vdd_action = [&](const bool create, const std::string_view operation_action) {
        const auto dispatch_error = create ? "Failed to start VDD create action"sv : "Failed to start VDD close action"sv;
        const auto requested_message = create ? "VDD create requested"sv : "VDD close requested"sv;
        tray_vdd_action_running = true;
        const auto operation_id = tray_state::begin_operation(std::string { operation_action });
        lock.unlock();
        update_tray_vdd_state();
        if (!dispatch_tray_vdd_action(create, operation_id)) {
          tray_vdd_action_running = false;
          tray_state::complete_operation(operation_id, false, {}, std::string { dispatch_error });
          update_tray_vdd_state();
          return action_error(dispatch_error);
        }
        return action_success(requested_message, operation_id);
      };

      if (action == "vdd_confirm_keep") {
        if (!enabled || !operation_id || *operation_id == 0) {
          return action_error("enabled and operation_id are required");
        }
        auto expected_operation_id = *operation_id;
        if (!tray_vdd_confirmation_operation_id.compare_exchange_strong(expected_operation_id, 0)) {
          return action_error("Virtual display confirmation is stale");
        }

        tray_state::set_vdd_confirmation(false);
        if (*enabled) {
          return action_success("Virtual display retained");
        }
        if (!tray_vdd_active()) {
          update_tray_vdd_state();
          return action_success("Virtual display is already closed");
        }
        const auto token = tray_vdd_confirmation_token;
        tray_vdd_action_running = true;
        lock.unlock();
        update_tray_vdd_state();
        if (!dispatch_tray_vdd_action(false, *operation_id, token)) {
          tray_vdd_action_running = false;
          update_tray_vdd_state();
          return action_error("Failed to start virtual display rollback");
        }
        return action_success("Virtual display rollback requested");
      }

      if (action == "vdd_create") {
        if (tray_vdd_action_running.load() || tray_vdd_action_cooldown.load() || tray_app_termination_running.load()) {
          return action_error("Another tray action is already in progress or VDD is cooling down");
        }
        if (tray_vdd_active()) {
          update_tray_vdd_state();
          return action_error("VDD is already active");
        }
        if (const auto error = vdd_prerequisite_error()) {
          return action_error(*error);
        }
        return start_vdd_action(true, action);
      }

      if (action == "vdd_destroy") {
        if (tray_vdd_action_running.load() || tray_vdd_action_cooldown.load() || tray_app_termination_running.load()) {
          return action_error("Another tray action is already in progress or VDD is cooling down");
        }
        if (!tray_vdd_active()) {
          update_tray_vdd_state();
          return action_error("VDD is not active");
        }
        if (config::video.vdd_keep_enabled) {
          update_tray_vdd_state();
          return action_error("VDD keep-enabled mode is active");
        }
        if (tray_vdd_confirmation_operation_id.exchange(0) != 0) {
          tray_state::set_vdd_confirmation(false);
        }
        return start_vdd_action(false, action);
      }

      if (action == "vdd_toggle_keep_enabled") {
        if (tray_vdd_action_running.load() || tray_vdd_action_cooldown.load()) {
          return action_error("VDD settings cannot change while an action is in progress or cooling down");
        }
        const bool next_enabled = enabled.value_or(!config::video.vdd_keep_enabled);
        if (next_enabled) {
          if (const auto error = vdd_prerequisite_error()) {
            return action_error(*error);
          }
        }
        config::video.vdd_keep_enabled = next_enabled;
        config::update_config({ { "vdd_keep_enabled", config::video.vdd_keep_enabled ? "true" : "false" } });
        update_tray_vdd_state();
        return action_success(config::video.vdd_keep_enabled ? "VDD keep-enabled mode enabled" : "VDD keep-enabled mode disabled");
      }

      if (action == "vdd_toggle_headless_create") {
        if (tray_vdd_action_running.load() || tray_vdd_action_cooldown.load()) {
          return action_error("VDD settings cannot change while an action is in progress or cooling down");
        }
        const bool next_enabled = enabled.value_or(!config::video.vdd_headless_create_enabled);
        if (next_enabled) {
          if (const auto error = vdd_prerequisite_error()) {
            return action_error(*error);
          }
        }
        config::video.vdd_headless_create_enabled = next_enabled;
        config::update_config({ { "vdd_headless_create", config::video.vdd_headless_create_enabled ? "true" : "false" } });
        update_tray_vdd_state();
        return action_success(config::video.vdd_headless_create_enabled ? "Headless VDD auto-create enabled" : "Headless VDD auto-create disabled");
      }

      if (action == "open_desktop") {
#ifdef _WIN32
        if (const auto error = open_big_screen()) {
          return action_error(*error);
        }
        return action_success("Big screen requested");
#else
        return action_error("The big screen is a Windows component");
#endif
      }

      if (action == "clear_app") {
        if (tray_vdd_action_running.load()) {
          return action_error("Another asynchronous tray action is already in progress");
        }
        if (tray_app_termination_running.exchange(true)) {
          return action_error("Application termination is already in progress");
        }

        const auto operation_id = tray_state::begin_operation(action);
        lock.unlock();
        if (!dispatch_app_termination(operation_id)) {
          tray_app_termination_running = false;
          tray_state::complete_operation(operation_id, false, {}, "Failed to start application termination");
          return action_error("Failed to start application termination");
        }
        return action_success("Application termination requested", operation_id);
      }

      if (action == "reset_display_device_config") {
        if (tray_vdd_action_running.load() || tray_vdd_action_cooldown.load()) {
          return action_error("Display device config cannot reset while a VDD action is in progress or cooling down");
        }
        BOOST_LOG(info) << "Resetting display device config from GUI tray"sv;
        const auto result = display_device::session_t::get().reset_persistence();
        const auto message = system_tray_i18n::display_reset_message(result);
        if (result == display_device::reset_result_e::completed) update_tray_vdd_state();
        // The tray acknowledges an accepted request and displays its actual state.
        const bool accepted = result == display_device::reset_result_e::completed || result == display_device::reset_result_e::pending;
        auto response = accepted ? action_success(message) : action_error(message);
        response["result"] = display_device::reset_result_name(result);
        return response;
      }

      if (action == "restart") {
        auto expected = tray_lifecycle_action_e::none;
        if (!tray_lifecycle_action.compare_exchange_strong(expected, tray_lifecycle_action_e::restart)) {
          return action_error("A Sunshine restart or shutdown is already in progress");
        }

        BOOST_LOG(info) << "Restart requested from GUI tray"sv;
        return action_success("Restart requested");
      }

      if (action == "shutdown") {
        auto expected = tray_lifecycle_action_e::none;
        if (!tray_lifecycle_action.compare_exchange_strong(expected, tray_lifecycle_action_e::shutdown)) {
          return action_error("A Sunshine restart or shutdown is already in progress");
        }

        BOOST_LOG(info) << "Shutting down Sunshine from GUI tray"sv;
        return action_success("Sunshine shutdown requested");
      }

      if (action == "notification_ack") {
        if (!notification_id || *notification_id == 0) {
          return action_error("notification_id is required");
        }
        if (!tray_state::acknowledge_notification(*notification_id)) {
          return action_error("Notification is stale or still actionable");
        }
        return action_success("Notification acknowledged");
      }

      return action_error("Unknown tray action");
    }

    void
    get_tray_state(resp_https_t response, req_https_t request, const auth_fn &auth) {
      if (!auth(response, request)) return;

      send_json(std::move(response), tray_state::to_json());
    }

    void
    get_client_fingerprint_rules_status(resp_https_t response, req_https_t request, const auth_fn &auth) {
      if (!auth(response, request)) return;

      const auto status = client_fingerprint::status();
      send_json(std::move(response), {
                                       { "status", true },
                                       { "revision", status.revision },
                                       { "source", status.source },
                                       { "last_error", status.last_error },
                                       { "remote_rules_enabled", status.remote_rules_enabled },
                                     });
    }

    void
    install_client_fingerprint_rules(resp_https_t response, req_https_t request, const auth_fn &auth) {
      constexpr std::size_t max_request_bytes = 600 * 1024;
      if (!check_json_content_type(response, request)) return;
      if (!auth(response, request)) return;
      if (request->content.size() == 0 || request->content.size() > max_request_bytes) {
        send_bad_request(std::move(response), "Rule request exceeds the size limit");
        return;
      }

      try {
        const auto body = nlohmann::json::parse(request->content.string());
        if (!body.is_object() || !body.contains("envelope") || !body.at("envelope").is_string()) {
          throw std::invalid_argument("envelope must be a string");
        }

        const auto &envelope = body.at("envelope").get_ref<const std::string &>();
        const auto result = client_fingerprint::install_signed_rules(envelope);
        if (!result) {
          send_bad_request(std::move(response), result.error);
          return;
        }
        send_json(std::move(response), {
                                         { "status", true },
                                         { "installed", result.installed },
                                         { "unchanged", result.unchanged },
                                         { "revision", result.revision },
                                       });
      }
      catch (const std::exception &e) {
        send_bad_request(std::move(response), e.what());
      }
    }

    void
    subscribe_tray_state(resp_https_t response, req_https_t request, const auth_fn &auth) {
      if (!auth(response, request)) return;

      auto subscriber = std::make_shared<tray_subscriber_t>();
      {
        const auto query = request->parse_query_string();
        const auto ack = query.find("launch_splash_ack");
        subscriber->launch_splash_ack = ack != query.end() && ack->second == "1";
      }
      subscriber->response = std::move(response);
      subscriber->response->close_connection_after_response = true;

      web::CaseInsensitiveMultimap headers;
      headers.emplace("Content-Type", "text/event-stream");
      headers.emplace("Cache-Control", "no-cache");
      headers.emplace("Connection", "keep-alive");
      headers.emplace("X-Accel-Buffering", "no");
      subscriber->response->write(headers);
      subscriber->response->send();

      {
        std::lock_guard lock { tray_subscribers_mutex };
        tray_subscribers.push_back(subscriber);
      }
      send_tray_event(subscriber, tray_state_event());
    }

    void
    tray_action(resp_https_t response, req_https_t request, const auth_fn &auth) {
      if (!check_json_content_type(response, request)) return;
      if (!auth(response, request)) return;

      std::stringstream ss;
      ss << request->content.rdbuf();

      try {
        const auto body = nlohmann::json::parse(ss.str());
        const auto action = body.value("action", ""s);
        std::optional<bool> enabled;
        if (body.contains("enabled")) {
          if (!body.at("enabled").is_boolean()) {
            throw std::invalid_argument("enabled must be a boolean");
          }
          enabled = body.at("enabled").get<bool>();
        }
        std::optional<std::uint64_t> notification_id;
        if (body.contains("notification_id")) {
          if (!body.at("notification_id").is_number_unsigned()) {
            throw std::invalid_argument("notification_id must be an unsigned integer");
          }
          notification_id = body.at("notification_id").get<std::uint64_t>();
        }
        std::optional<std::uint64_t> operation_id;
        if (body.contains("operation_id")) {
          if (!body.at("operation_id").is_number_unsigned()) {
            throw std::invalid_argument("operation_id must be an unsigned integer");
          }
          operation_id = body.at("operation_id").get<std::uint64_t>();
        }
        if (action == "launch_splash_shown") {
          // The Panel has the launch splash on the display with its first frame painted. This answers a waiting app start, so it takes no lock of the other actions.
          const auto launch_id = body.value("launch_id", ""s);
          const auto number = [&](const char *key) -> std::int64_t {
            return body.contains(key) && body.at(key).is_number_integer() ? body.at(key).get<std::int64_t>() : 0;
          };
          const bool taken = !launch_id.empty() && launch_splash::note_shown(launch_id, number("panel_ms"), number("prepare_ms"));
          nlohmann::json reply = taken ? action_success("Launch splash noted") : action_error("Launch splash is stale or not waiting");
          reply["action"] = action;
          reply["tray_state"] = tray_state::to_json();
          send_json(std::move(response), reply);
          return;
        }
        auto result = run_tray_action(action, enabled, notification_id, operation_id);
        result["action"] = action;
        result["tray_state"] = tray_state::to_json();

        if (result.value("status", false) && (action == "restart" || action == "shutdown")) {
          send_json(std::move(response), result, [action](const auto &error) {
            if (error) {
              BOOST_LOG(debug) << "Tray "sv << action << " response did not reach the client: "sv << error.message();
            }

            if (action == "restart") {
              platf::restart("tray");
              return;
            }

#ifdef _WIN32
            const auto exit_code = GetConsoleWindow() == NULL ? ERROR_SHUTDOWN_IN_PROGRESS : 0;
#else
            constexpr auto exit_code = 0;
#endif
            lifetime::exit_sunshine(exit_code, true);
          });
          return;
        }

        send_json(std::move(response), result);
      }
      catch (const std::exception &e) {
        send_json(std::move(response), {
                                         { "status", false },
                                         { "error", e.what() },
                                         { "tray_state", tray_state::to_json() },
                                       });
      }
    }

  }  // namespace

  int
  launch_splash_ack_listeners() {
    std::lock_guard lock { tray_subscribers_mutex };
    return static_cast<int>(std::count_if(tray_subscribers.begin(), tray_subscribers.end(), [](const auto &subscriber) {
      return subscriber->launch_splash_ack && subscriber->alive.load(std::memory_order_acquire);
    }));
  }

  void
  register_routes(https_server_t &server, auth_fn state_auth, auth_fn action_auth) {
    update_tray_vdd_state();
    tray_state::set_change_sink(&publish_tray_state);
    if (!tray_keepalive_started.exchange(true)) {
      schedule_tray_keepalive();
    }
    server.resource["^/api/tray/state$"]["GET"] = [state_auth](resp_https_t response, req_https_t request) {
      get_tray_state(std::move(response), std::move(request), state_auth);
    };
    server.resource["^/api/tray/events$"]["GET"] = [state_auth](resp_https_t response, req_https_t request) {
      subscribe_tray_state(std::move(response), std::move(request), state_auth);
    };
    server.resource["^/api/tray/action$"]["POST"] = [action_auth](resp_https_t response, req_https_t request) {
      tray_action(std::move(response), std::move(request), action_auth);
    };
    server.resource["^/api/tray/client-fingerprint-rules$"]["GET"] = [state_auth](resp_https_t response, req_https_t request) {
      get_client_fingerprint_rules_status(std::move(response), std::move(request), state_auth);
    };
    server.resource["^/api/tray/client-fingerprint-rules$"]["POST"] = [action_auth](resp_https_t response, req_https_t request) {
      install_client_fingerprint_rules(std::move(response), std::move(request), action_auth);
    };
  }

}  // namespace tray_http
