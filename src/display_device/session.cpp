// standard includes
#include <boost/optional/optional_io.hpp>
#include <boost/process/v1.hpp>
#include <future>
#include <thread>
#include <utility>

// local includes
#include "artwork_display.h"
#include "bounded_call.h"
#include "deferred_mode.h"
#include "parsed_config.h"
#include "session.h"
#include "src/globals.h"
#include "src/hdr/session_target.h"
#include "src/platform/common.h"
#include "src/platform/windows/display_device/session_listener.h"
#include "src/platform/windows/display_device/windows_utils.h"
#ifdef _WIN32
  #include "src/file_handler.h"
  #include "src/platform/windows/display_device/settings_topology.h"
  #include "src/platform/windows/privacy_screen.h"
  #include "src/platform/windows/vulkan_hdr_bridge_session.h"
  #include "src/stream.h"
#endif
#include "src/process.h"
#include "src/rtsp.h"
#include "to_string.h"
#include "vdd_ioctl.h"
#include "vdd_utils.h"

namespace display_device {

  class session_t::StateRetryTimer {
  public:
    /**
     * @brief A constructor for the timer.
     * @param mutex A shared mutex for synchronization.
     * @warning Because we are keeping references to shared parameters, we MUST ensure they outlive this object!
     */
    StateRetryTimer(std::mutex &mutex, std::chrono::seconds timeout = std::chrono::seconds { 5 }):
        mutex { mutex }, timeout_duration { timeout }, timer_thread {
          std::thread { [this]() {
            std::unique_lock<std::mutex> lock { this->mutex };
            while (keep_alive) {
              can_wake_up = false;
              // Keep a local deadline while wait_until releases the shared mutex.
              auto deadline = next_wake_up_time;
              if (rotation_retry && (!deadline || rotation_due < *deadline)) deadline = rotation_due;
              if (deadline) {
                sleep_cv.wait_until(lock, *deadline, [this]() { return can_wake_up; });
              }
              else {
                // We're going to sleep forever until manually woken up
                sleep_cv.wait(lock, [this]() { return can_wake_up; });
              }

              if (!keep_alive) break;
              if (rotation_retry && std::chrono::steady_clock::now() >= rotation_due) {
                if (rotation_retry()) rotation_retry = nullptr;
                else {
                  rotation_interval = std::min(rotation_interval * 2, std::chrono::seconds { 60 });
                  rotation_due = std::chrono::steady_clock::now() + rotation_interval;
                }
              }
              if (next_wake_up_time) {
                // Timer has just been started, or we have waited for the required amount of time.
                // We can check which case it is by comparing time points.

                const auto now { std::chrono::steady_clock::now() };
                if (now < *next_wake_up_time) {
                  // Thread has been woken up manually to synchronize the time points.
                  // We do nothing and just go back to waiting with a new time point.
                }
                else {
                  next_wake_up_time = boost::none;

                  const auto result { !this->retry_function || this->retry_function() };
                  if (!result) {
                    next_wake_up_time = now + this->timeout_duration;
                  }
                }
              }
              else {
                // Timer has been stopped.
                // We do nothing and just go back to waiting until notified (unless we are killing the thread).
              }
            }
          } }
        } {
    }

    /**
     * @brief A destructor for the timer that gracefully shuts down the thread.
     */
    ~StateRetryTimer() {
      {
        std::lock_guard lock { mutex };
        keep_alive = false;
        next_wake_up_time = boost::none;
        wake_up_thread();
      }

      timer_thread.join();
    }

    /**
     * @brief Start or stop the timer thread.
     * @param retry_function Function to be executed every X seconds.
     *                       If the function returns true, the loop is stopped.
     *                       If the function is of type nullptr_t, the loop is stopped.
     * @warning This method does NOT acquire the mutex! It is intended to be used from places
     *          where the mutex has already been locked.
     */
    void
    setup_timer(std::function<bool()> retry_function) {
      this->retry_function = std::move(retry_function);

      if (this->retry_function) {
        next_wake_up_time = std::chrono::steady_clock::now() + timeout_duration;
      }
      else {
        if (!next_wake_up_time) {
          return;
        }

        next_wake_up_time = boost::none;
      }

      wake_up_thread();
    }

    // Share the worker, never replace the pending topology/lock-screen callback.
    void
    retry_rotation(std::function<bool()> retry) {
      rotation_retry = std::move(retry);
      rotation_interval = timeout_duration;
      rotation_due = std::chrono::steady_clock::now() + timeout_duration;
      wake_up_thread();
    }

  private:
    /**
     * @brief Manually wake up the thread.
     */
    void
    wake_up_thread() {
      can_wake_up = true;
      sleep_cv.notify_one();
    }

    std::mutex &mutex; /**< A reference to a shared mutex. */
    std::chrono::seconds timeout_duration { 5 }; /**< A retry time for the timer. */
    std::function<bool()> retry_function; /**< Function to be executed until it succeeds. */
    std::function<bool()> rotation_retry;
    std::chrono::seconds rotation_interval {};
    std::chrono::steady_clock::time_point rotation_due {};

    std::condition_variable sleep_cv; /**< Condition variable for waking up thread. */

    bool can_wake_up { false }; /**< Safeguard for the condition variable to prevent sporadic thread wake ups. */
    bool keep_alive { true }; /**< A kill switch for the thread when it has been woken up. */
    boost::optional<std::chrono::steady_clock::time_point> next_wake_up_time; /**< Next time point for thread to wake up. */
    /**< A timer thread. Declared last: it starts in the constructor and reads every member above, which are only constructed before it when it comes after them. */
    std::thread timer_thread;
  };

  session_t::deinit_t::~deinit_t() {
#ifdef _WIN32
    platf::vulkan_hdr_bridge::shutdown_cleanup();
#endif
    // 清理事件监听器
    SessionEventListener::deinit();

    // 兜底：退出时如果 VDD 仍存在且 vdd_keep_enabled=false，直接销毁
    // 使用 nolog 版本，因为析构时 boost::log 可能已被销毁
    if (!config::video.vdd_keep_enabled) {
#ifdef _WIN32
      auto &session = session_t::get();
      std::lock_guard lock { session.mutex };
      // A locked console may still need its last active path at next startup.
      if (session.pending_restore_ && session.settings.load_privacy_baseline()) return;
#endif
      vdd_utils::destroy_vdd_monitor_nolog();
    }
  }

  session_t &
  session_t::get() {
    static session_t session;
    return session;
  }

  std::unique_ptr<session_t::deinit_t>
  session_t::init(bool skip_recovery) {
#ifdef _WIN32
    // Remove a registration left behind by a terminated Sunshine process
    // before recovering display state or accepting a new stream.
    platf::vulkan_hdr_bridge::startup_cleanup();
#endif
    session_t::get().settings.set_filepath(platf::appdata() / "original_display_settings.json");

    // 初始化会话事件监听器（用于检测解锁事件）
    SessionEventListener::init();

    // The recovery reads the display stack (CCD), and DisplayConfigGetDeviceInfo can block for minutes in the graphics driver: most "host hangs at start"
    // reports (hang:main-startup) stand in get_monitor_device_path_wstr, with the web UI not yet bound and no way to read the log. Start-up waits for the
    // recovery a bounded time; a call that does not return runs on by itself and holds the session lock, so a stream that starts later waits behind it
    // instead of changing the display under a recovery that has not finished.
    constexpr std::chrono::seconds recovery_wait { 20 };
    if (skip_recovery) {
      BOOST_LOG(warning) << "Safe mode: the display recovery of the start is skipped";
    }
    else if (!run_bounded([] { session_t::get().restore_state(); }, recovery_wait)) {
      BOOST_LOG(error) << "The display recovery did not finish within " << recovery_wait.count()
                       << " s (the display driver does not answer); the host starts without waiting for it";
    }
    return std::make_unique<deinit_t>();
  }

  void
  session_t::clear_vdd_state() {
    current_device_prep.reset();
    current_vdd_prep.reset();
    current_use_vdd.reset();
    // 常驻或无头保护会留下 VDD，它之后的首次 HDR 提交仍需要强制项，
    // 新建标记留到 VDD 显示配置成功应用时再清除。
    pending_vdd_.clear(false);
    // 恢复原始的 output_name，避免下一个会话使用已销毁的 VDD 设备 ID
    if (original_output_name) {
      config::video.output_name = *original_output_name;
      original_output_name.reset();
      BOOST_LOG(debug) << "已恢复原始 output_name: " << config::video.output_name;
    }
  }

  void
  session_t::cancel_pending_display_retry() {
    pending_restore_ = false;
    SessionEventListener::clear_unlock_task();
    timer->setup_timer(nullptr);
  }

  void
  session_t::stop_timer_and_clear_vdd_state() {
    cancel_pending_display_retry();
    clear_vdd_state();
  }

  namespace {
    /**
     * @brief Get client identifier from session.
     * @details Prioritizes client certificate UUID (stored in env) over client_name as it is more stable.
     * @param session The launch session containing client information.
     * @return Client identifier string, or empty string if not available.
     */
    std::string
    get_client_id_from_session(const rtsp_stream::launch_session_t &session) {
      if (!session.client_cert_uuid.empty()) {
        return session.client_cert_uuid;
      }

      // 兼容尚未通过独立字段传递 client_cert_uuid、只写入启动环境的内部调用方。
      if (auto cert_uuid_it = session.env.find("SUNSHINE_CLIENT_CERT_UUID");
        cert_uuid_it != session.env.end()) {
        if (std::string cert_uuid = cert_uuid_it->to_string(); !cert_uuid.empty()) {
          return cert_uuid;
        }
      }

      if (!session.client_name.empty() && session.client_name != "unknown") {
        return session.client_name;
      }

      return {};
    }

    /**
     * @brief Wait for VDD device to be available (active or inactive).
     * @param device_zako Output parameter for the device ID.
     * @param max_attempts Maximum number of retry attempts.
     * @param initial_delay Initial delay between retries.
     * @param max_delay Maximum delay between retries.
     * @return true if device was found (active or inactive), false otherwise.
     */
    bool
    wait_for_vdd_device(std::string &device_zako, int max_attempts,
      std::chrono::milliseconds initial_delay,
      std::chrono::milliseconds max_delay) {
      return vdd_utils::retry_with_backoff(
        [&device_zako]() {
          device_zako = display_device::find_device_by_friendlyname(ZAKO_NAME);
          if (device_zako.empty()) {
            BOOST_LOG(debug) << "VDD device not found by friendly name";
            return false;
          }

          // Device found by friendly name - that's all we need
          // It can be activated later during display configuration
          BOOST_LOG(debug) << "VDD device found: " << device_zako;
          return true;
        },
        { .max_attempts = max_attempts,
          .initial_delay = initial_delay,
          .max_delay = max_delay,
          .context = "Waiting for VDD device availability" });
    }

    bool
    wait_for_vdd_device_departure(int max_attempts,
      std::chrono::milliseconds initial_delay,
      std::chrono::milliseconds max_delay) {
      return vdd_utils::retry_with_backoff(
        []() {
          return display_device::find_device_by_friendlyname(ZAKO_NAME).empty();
        },
        { .max_attempts = max_attempts,
          .initial_delay = initial_delay,
          .max_delay = max_delay,
          .context = "Waiting for VDD monitor departure" });
    }

    /**
     * @brief Attempt to recover VDD device with retries.
     * @param client_id Client identifier for the VDD monitor.
     * @param client_name Client name for getting physical size from config.
     * @param hdr_brightness hdr_brightness_t.
     * @param device_zako Output parameter for the device ID.
     * @return true if recovery succeeded, false otherwise.
     */
    bool
    try_recover_vdd_device(const std::string &client_id, const std::string &client_name, const vdd_utils::hdr_brightness_t &hdr_brightness, std::string &device_zako) {
      constexpr int max_retries = 3;
      const vdd_utils::physical_size_t physical_size = vdd_utils::get_client_physical_size(client_name);

      // 复用模式使用固定标识符，否则使用客户端ID
      const std::string vdd_identifier = config::video.vdd_reuse ? "shared_vdd" : client_id;

      for (int retry = 1; retry <= max_retries; ++retry) {
        BOOST_LOG(info) << "正在执行第" << retry << "次VDD恢复尝试...";

        if (!vdd_utils::create_vdd_monitor(vdd_identifier, hdr_brightness, physical_size)) {
          BOOST_LOG(error) << "创建虚拟显示器失败，尝试" << retry << "/" << max_retries;
          if (retry < max_retries) {
            std::this_thread::sleep_for(std::chrono::seconds(1 << retry));
          }
          continue;
        }

        if (wait_for_vdd_device(device_zako, 5, 233ms, 2000ms)) {
          BOOST_LOG(info) << "VDD设备恢复成功！";
          return true;
        }

        BOOST_LOG(error) << "VDD设备检测失败，正在第" << retry << "/" << max_retries << "次重试...";
        if (retry < max_retries) {
          std::this_thread::sleep_for(std::chrono::seconds(1 << retry));
        }
      }

      return false;
    }

    session_t::configure_result_t
    make_apply_configure_result(settings_t::apply_result_t apply_result) {
      using configure_result_e = session_t::configure_result_t::result_e;
      using apply_result_e = settings_t::apply_result_t::result_e;

      configure_result_e result { configure_result_e::success };
      std::string hint { "Try setting the display, resolution, refresh rate, HDR, and VDD options to Auto, then start the session again." };

      switch (apply_result.result) {
        case apply_result_e::success:
          result = configure_result_e::success;
          hint = {};
          break;
        case apply_result_e::topology_fail:
          result = configure_result_e::topology_fail;
          hint = "Check that the target display or virtual display is available, then set display/VDD options to Auto and try again.";
          break;
        case apply_result_e::primary_display_fail:
          result = configure_result_e::primary_display_fail;
          hint = "Set the target display to Auto or choose a connected display that Windows can make primary.";
          break;
        case apply_result_e::modes_fail:
          result = configure_result_e::modes_fail;
          hint = "Choose a resolution and refresh rate supported by the display, or set resolution and FPS to Auto.";
          break;
        case apply_result_e::hdr_states_fail:
          result = configure_result_e::hdr_states_fail;
          hint = "Disable HDR for this session or make sure the selected display supports the requested HDR mode.";
          break;
        case apply_result_e::color_profile_fail:
          result = configure_result_e::hdr_states_fail;
          hint = "Use the system color profile, or reinstall the selected ICC profile and try again.";
          break;
        case apply_result_e::file_save_fail:
          result = configure_result_e::file_save_fail;
          hint = "Check Sunshine's app data folder permissions and free disk space, then try again.";
          break;
        case apply_result_e::revert_fail:
          result = configure_result_e::revert_fail;
          hint = "Restore Windows display settings manually or reset Sunshine display persistence before retrying.";
          break;
      }

      return { result, apply_result.get_error_message(), hint };
    }

  }  // namespace

  session_t::vdd_stage_result_e
  session_t::apply_vdd_display_stage(const parsed_config_t &config,
    const boost::optional<device_info_map_t> &pre_vdd_devices,
    bool monitor_created) {
    if (config.vdd_prep != parsed_config_t::vdd_prep_e::no_operation &&
        !vdd_utils::apply_vdd_prep(config.device_id, config.vdd_prep, pre_vdd_devices)) {
      return vdd_stage_result_e::topology_failed;
    }

    // 仅在 VDD 预期已经激活后检查 Windows 是否已发布目标模式。
    // 锁屏场景会在解锁后执行本阶段；SYSTEM+RDP 不进入本阶段。
    if (config.resolution && config.refresh_rate) {
      const display_mode_t requested_mode { *config.resolution, *config.refresh_rate };
      if (!vdd_utils::wait_for_mode_publication(config.device_id, requested_mode)) {
        BOOST_LOG(error) << "VDD monitor did not publish "
                         << to_string(*config.resolution) << "@" << to_string(*config.refresh_rate);
        // 请求模式未发布时缓存可能已过期（如驱动在运行期间被外部重置），
        // 丢弃缓存让下一次会话准备重新发送完整 SETMODES。
        vdd_utils::invalidate_session_mode_cache();
        return vdd_stage_result_e::modes_failed;
      }
    }

    // 仅对新创建/重建的显示器复位 HDR：已保留的显示器在恢复时状态未变，
    // 先关再开会造成一次所有屏幕可见的 HDR 提交闪烁。
    // 此处失败不作为最终错误，实际 HDR 操作及结果仍以 settings_t 为准。
    if (config.change_hdr_state && monitor_created && !vdd_utils::set_hdr_state(false)) {
      BOOST_LOG(debug) << "首次设置HDR状态失败，等待设备稳定后重试";
      std::this_thread::sleep_for(500ms);
      vdd_utils::set_hdr_state(false);
    }

    return vdd_stage_result_e::ready;
  }

#ifdef _WIN32
  std::optional<bool>
  session_t::rotate_display(int angle, const streaming::capture_target_result_t &selected, streaming::capture_target_t::rotation_t &capture) {
    std::lock_guard lock { mutex };
    if (!selected.target || capture.name.empty() || capture.device_id.empty()) return std::nullopt;
    auto display = w_utils::read_display_rotation(capture.name, {});
    if (!display || display->device_id != capture.device_id ||
        !capture.pin(*selected.target, selected.display_request_alive)) return std::nullopt;
    display->owner = selected.display_request_alive;
    const bool result = rotations.rotate(selected.display_request_alive, *display, angle);
    // Once Windows accepted the change, a concurrent stop owns cleanup and
    // cannot retroactively turn the successful write into a conflict.
    if (!result && (display->stale || !selected.display_request_alive->load())) return std::nullopt;
    return result;
  }

  void
  session_t::restore_finished_rotations() {
    std::lock_guard lock { mutex };
    if (!rotations.restore_finished(w_utils::rotation_by_id)) retry_rotations();
  }

  void
  session_t::retry_rotations() {
    timer->retry_rotation([this]() {
      if (w_utils::is_user_session_locked()) return false;
      return rotations.resume(w_utils::rotation_by_id);
    });
  }
#endif

  session_t::configure_result_t
  session_t::configure_display(const config::video_t &config,
    const rtsp_stream::launch_session_t &session,
    bool is_reconfigure, const display_intent_t *resolved_intent) {
    std::lock_guard lock { mutex };
#ifdef _WIN32
    if (privacy_.configured()) {
      if (privacy_.acquire()) {
        // Rebuilding a live VDD would expose an unprotected topology mid-session.
        return { configure_result_t::result_e::privacy_screen_fail,
          "The current stream owns the privacy screen.", "Disconnect before changing its display mode." };
      }
      restore_state_impl();
    }
    else if (pending_restore_ && settings.load_privacy_baseline()) {
      restore_state_impl();
    }
    if (pending_restore_ && settings.load_privacy_baseline()) {
      return { configure_result_t::result_e::privacy_screen_fail,
        "Windows has not restored the previous physical display layout.",
        "Unlock the host and reconnect after the original displays are available." };
    }
#endif

    // 恢复运行中的应用时可能换成另一个客户端。取消旧的延迟恢复任务，
    // 但在完成模式兼容性判断前保留当前 VDD；仅客户端身份变化不要求重建。
    if (!is_reconfigure) {
      if (const std::string new_client_id = get_client_id_from_session(session);
        !current_vdd_client_id.empty() && !new_client_id.empty() &&
        current_vdd_client_id != new_client_id) {
        BOOST_LOG(info) << "New client is resuming the app; preserving the current VDD while checking the requested mode";
        cancel_pending_display_retry();
      }
    }

    const auto intent = resolved_intent ? *resolved_intent : resolve_display_intent(config, session);
    auto parsed_config = make_parsed_config(config, session, is_reconfigure, intent);
    if (!parsed_config) {
      BOOST_LOG(error) << "Failed to parse configuration for the display device settings!";
      restore_state_impl(revert_reason_e::config_cleanup);
      return {
        configure_result_t::result_e::parse_fail,
        "Failed to parse display configuration.",
        "Set display, VDD, resolution, refresh rate, and HDR options to Auto or valid values, then try again."
      };
    }

#ifdef _WIN32
    // Undo the temporary overlay before SETMODES, topology changes and any
    // persistent CCD writes. Restore it on success and rollback alike.
    auto resume_rotation = util::fail_guard([this]() {
      if (!rotations.resume(w_utils::rotation_by_id)) retry_rotations();
    });
    if (!rotations.suspend(w_utils::rotation_by_id)) {
      return { configure_result_t::result_e::modes_fail,
        "Could not suspend a stream rotation.", "Unlock the host and retry the display change." };
    }
    const auto &rotation_id = parsed_config->use_vdd.value_or(false) ? current_vdd_device_id : parsed_config->device_id;
    if (is_reconfigure && parsed_config->resolution &&
        config.resolution_change == static_cast<int>(parsed_config_t::resolution_change_e::automatic) &&
        rotations.swaps_axes(rotation_id, session.display_request_alive)) {
      std::swap(parsed_config->resolution->width, parsed_config->resolution->height);
    }
#endif

    // Parsing is side-effect free. From this point on, parsed_config is the
    // single source of truth for whether this session needs VDD preparation.
    const bool rdp_session_active = display_device::w_utils::is_current_session_rdp();
    const bool is_rdp_blocking_vdd = !is_running_as_system_user && rdp_session_active;
    const bool use_vdd = parsed_config->use_vdd.value_or(false);
    const bool should_prepare_vdd = use_vdd && !is_rdp_blocking_vdd;
    const bool is_system_rdp_vdd_session = should_prepare_vdd && is_running_as_system_user && rdp_session_active;
#ifdef _WIN32
    if (intent.privacy_artwork) {
      parsed_config->device_id = select_artwork_display(enum_available_devices(), parsed_config->device_id);
      if (parsed_config->device_id.empty()) {
        return { configure_result_t::result_e::privacy_screen_fail,
          "No physical display is available for the privacy artwork.",
          "Connect a physical display or choose the exclusive virtual display mode." };
      }
    }
    const bool exclusive_vdd_off = session.physical_screen_mode == physical_screen_mode_e::off;
    const bool protect_topology = intent.privacy_artwork || exclusive_vdd_off;
    if (protect_topology && (rdp_session_active || config.capture_target == "window" || settings.is_changing_settings_going_to_fail())) {
      return { configure_result_t::result_e::privacy_screen_fail,
        "The physical screen mode requires an accessible console desktop and monitor capture.",
        "Unlock the host, select display capture, then reconnect." };
    }
#endif
    if (use_vdd && is_rdp_blocking_vdd) {
      BOOST_LOG(info) << "[Display] RDP环境：强制使用RDP虚拟显示器，跳过VDD准备";
    }

    // A capture preference alone must not require a VDD for a physical target.
    // Keep the hard prerequisite for sessions that actually prepare a VDD.
    if (should_prepare_vdd) {
      const auto vdd_status = vdd_utils::get_vdd_status();
      if (!vdd_status.is_usable()) {
        const bool missing = !vdd_status.installed;
        BOOST_LOG(error) << "VDD was requested, but the ZakoVDD adapter is " << (missing ? "not installed" : "not healthy");
        return {
          missing ? configure_result_t::result_e::vdd_not_installed : configure_result_t::result_e::vdd_unavailable,
          missing ? "The virtual display driver is not installed." : "The virtual display driver is installed but unavailable.",
          missing ?
            "Open Sunshine settings, install the virtual display driver, then try again." :
            "Open Sunshine settings, repair the virtual display driver or restart Windows if requested, then try again."
        };
      }
    }

    const bool vulkan_hdr_bridge_requested =
      should_prepare_vdd && !is_system_rdp_vdd_session &&
      display_prepared_for_hdr(config, session) && config.vdd_vulkan_hdr_bridge;
    const bool will_disable_physical_displays =
      should_prepare_vdd && !is_system_rdp_vdd_session &&
      parsed_config->vdd_prep == parsed_config_t::vdd_prep_e::display_off;

    // 在创建 VDD 可能使 Windows 自动激活显示器、Sunshine 应用目标布局之前保存拓扑。
    if (should_prepare_vdd) {
#ifdef _WIN32
      if (exclusive_vdd_off) {
        if (!settings.save_privacy_baseline()) {
          return { configure_result_t::result_e::privacy_screen_fail,
            "The original monitor layout could not be saved.", "Check the active console displays and Sunshine settings folder." };
        }
        current_use_vdd = true;
        current_vdd_prep = parsed_config->vdd_prep;
      }
#endif
      const bool vdd_already_exists = !display_device::find_device_by_friendlyname(ZAKO_NAME).empty();
      if (will_disable_physical_displays) {
        settings.capture_audio_sink();
      }

      if (pending_restore_ && settings.has_persistent_data()) {
        BOOST_LOG(info) << (vdd_already_exists ?
                              "有待恢复的设置且 VDD 仍存在，保留原有初始拓扑" :
                              "有待恢复的设置，保留原有初始拓扑");
        cancel_pending_display_retry();
      }
      else if (vdd_already_exists) {
        BOOST_LOG(debug) << "VDD already exists, skipping initial topology save (topology may be corrupted)";
      }
      else if (!is_system_rdp_vdd_session) {
        pending_vdd_.initial_topology = get_current_topology();
        BOOST_LOG(debug) << "Pre-saved initial topology before VDD creation: " << to_string(*pending_vdd_.initial_topology);
      }

      boost::optional<device_info_map_t> captured_pre_vdd_devices;
      bool monitor_created { false };
      const auto prepare_result = prepare_vdd(*parsed_config, session, captured_pre_vdd_devices, monitor_created);
      if (captured_pre_vdd_devices) {
        pending_vdd_.pre_vdd_devices = std::move(*captured_pre_vdd_devices);
      }
      // 标记只在 VDD 显示配置成功应用后清除：首次配置被延迟后，重试会沿用同一个 VDD，
      // 不能在再次准备时把尚未消费的强制提交资格冲掉。
      if (monitor_created) {
        pending_vdd_.monitor_created = true;
      }

      if (prepare_result != vdd_stage_result_e::ready) {
        if (will_disable_physical_displays) {
          settings.release_audio_sink();
        }

        const bool modes_failed = prepare_result == vdd_stage_result_e::modes_failed;
        BOOST_LOG(error) << (modes_failed ?
                               "Failed to update the VDD mode list" :
                               "Failed to prepare the VDD device");
        restore_state_impl(revert_reason_e::config_cleanup);
        return {
          modes_failed ? configure_result_t::result_e::modes_fail : configure_result_t::result_e::vdd_create_failed,
          modes_failed ? "Sunshine could not configure the requested virtual display mode." : "Sunshine could not create the virtual display.",
          modes_failed ?
            "Choose a resolution and refresh rate supported by the virtual display, or set resolution and FPS to Auto." :
            "Repair the virtual display driver in Sunshine settings, then try again."
        };
      }
    }

    // 保存当前会话的配置模式（可能包含客户端的override）
    current_device_prep = parsed_config->device_prep;
    current_vdd_prep = parsed_config->vdd_prep;
    current_use_vdd = parsed_config->use_vdd;

    if (is_system_rdp_vdd_session) {
      // SYSTEM 服务可以在 RDP 会话中创建 VDD，但此时 Windows 无法提供
      // 可靠的交互式 CCD 拓扑。因此这里不修改拓扑和显示设置，最终由编码器探测
      // 确认 VDD 是否可捕获，避免在持有会话锁时等待一个不会改变处理结果的条件。
      BOOST_LOG(info) << "[Display] SYSTEM RDP session: VDD is ready; skipping topology and display-setting changes";
      // 这个分支不应用显示设置，HDR 首次提交还没发生，新建标记留给之后的配置。
      pending_vdd_.clear(false);
      timer->setup_timer(nullptr);
      return {
        configure_result_t::result_e::success,
        {},
        {}
      };
    }

    const bool should_defer_display_settings = settings.is_changing_settings_going_to_fail();
#ifdef _WIN32
    if (protect_topology && should_defer_display_settings) {
      restore_state_impl(revert_reason_e::config_cleanup);
      return { configure_result_t::result_e::privacy_screen_fail,
        "Windows display settings are unavailable.", "Unlock the console desktop and reconnect." };
    }
#endif
    if (should_defer_display_settings) {
      timer->setup_timer([this, config_copy = *parsed_config, client_name = session.client_name,
                           client_cert_uuid = session.client_cert_uuid,
                           enable_hdr = session.enable_hdr,
                           hdr_target_source = session.hdr_target_source,
                           hdr_capabilities = session.hdr_capabilities,
                           initial_topology = pending_vdd_.initial_topology,
                           pre_vdd_devices = pending_vdd_.pre_vdd_devices,
                           monitor_created = pending_vdd_.monitor_created,
                           should_prepare_vdd,
                           mode = deferred_mode_t { get_client_id_from_session(session), should_prepare_vdd ? parsed_config->device_id : "", session.display_request_alive },
                           vulkan_hdr_bridge_requested]() mutable {
        if (!mode.owner_active()) return true;
        if (settings.is_changing_settings_going_to_fail()) {
          BOOST_LOG(warning) << "[Display Deferred Retry] CCD access is still unavailable; retrying later";
          return false;
        }

        auto retry_session = rtsp_stream::launch_session_t {};
        retry_session.client_name = client_name;
        retry_session.client_cert_uuid = client_cert_uuid;
        retry_session.enable_hdr = enable_hdr;
        retry_session.use_vdd = should_prepare_vdd;
        retry_session.hdr_target_source = hdr_target_source;
        if (!client_cert_uuid.empty()) {
          retry_session.env["SUNSHINE_CLIENT_CERT_UUID"] = client_cert_uuid;
        }
        retry_session.hdr_capabilities = hdr_capabilities;

        // 延迟任务不能在会话准备或采集期间重建显示路径。NVHTTP 准备计数覆盖
        // configure_display 返回到 RTSP ticket 发布之间的窗口；ticket 和活跃
        // 会话计数覆盖后续握手及串流生命周期。之后才进入的请求会阻塞在本锁上。
        if (rtsp_stream::session_starting_or_active()) {
          // Never run topology preparation or failure cleanup underneath live capture.
          const auto result = mode.apply_when_released(
            streaming::display_mode_gate, current_vdd_client_id, current_vdd_device_id,
            settings.active_mode_change_needed(config_copy),
            [&]() -> std::optional<bool> {
#ifdef _WIN32
              auto resume_rotation = util::fail_guard([this]() {
                if (!rotations.resume(w_utils::rotation_by_id)) retry_rotations();
              });
              if (!rotations.suspend(w_utils::rotation_by_id)) return std::nullopt;
#endif
              return settings.apply_active_display_mode(config_copy);
            });
          using mode_result = deferred_mode_t::result_e;
          if (result == mode_result::stale) return true;
          if (result == mode_result::retry) {
            BOOST_LOG(warning) << "[Display Deferred Retry] Active display mode unavailable; retrying later";
            return false;
          }
          if (result == mode_result::failed) {
            BOOST_LOG(warning) << "[Display Deferred Retry] Could not apply active display mode; continuing stream";
          }

          if (should_prepare_vdd && client_cert_uuid == current_vdd_identifier && config_copy.device_id == current_vdd_device_id) {
            if (!hdr::apply_vdd_calibration(retry_session, config_copy.device_id)) {
              BOOST_LOG(warning) << "[Display Deferred Retry] Could not restore the client HDR calibration; reconnect to retry";
            }
          }
          BOOST_LOG(debug) << "[Display Deferred Retry] Skipping topology changes for an active session";
          return true;
        }

        if (!mode.owner_active()) return true;
#ifdef _WIN32
        if (!rotations.restore_finished(w_utils::rotation_by_id)) return false;
#endif
        if (should_prepare_vdd) {
          const auto vdd_stage_result = apply_vdd_display_stage(config_copy, pre_vdd_devices, monitor_created);
          if (vdd_stage_result == vdd_stage_result_e::modes_failed) {
            BOOST_LOG(warning) << "[Display Deferred Retry] The rebuilt VDD has not published the requested mode yet; retrying later";
            vdd_utils::invalidate_session_mode_cache();
            return false;
          }
          if (vdd_stage_result == vdd_stage_result_e::topology_failed) {
            BOOST_LOG(warning) << "[Display Deferred Retry] The VDD topology change is still unavailable; retrying without tearing down the active monitor";
            return false;
          }
        }

        if (!settings.apply_config(config_copy, retry_session, initial_topology, monitor_created)) {
          BOOST_LOG(warning) << "[Display Deferred Retry] Applying display settings failed; stopping retries while allowing the stream to continue";
          // WARNING! After call to the method below, this lambda function is no longer valid!
          // DO NOT access anything from the capture list!
          restore_state_impl(revert_reason_e::config_cleanup);
          return true;
        }
#ifdef _WIN32
        else if (vulkan_hdr_bridge_requested) {
          if (!platf::vulkan_hdr_bridge::enable_for_vdd_hdr_session()) {
            BOOST_LOG(warning) << "Vulkan HDR bridge validation or registration failed; continuing without the workaround";
          }
        }
        else {
          platf::vulkan_hdr_bridge::disable();
        }
#endif
        BOOST_LOG(info) << "[Display Deferred Retry] Display settings applied successfully";
        pending_vdd_.clear(should_prepare_vdd);
        return true;
      });

      BOOST_LOG(warning) << "[Display Deferred Retry] CCD access is unavailable; allowing the stream to start and scheduling a display-settings retry";
      return {
        configure_result_t::result_e::deferred_retry,
        "Display settings cannot be changed yet; Sunshine will retry while the stream starts.",
        "Unlock the desktop, make sure Windows display settings are available, and Sunshine will retry automatically."
      };
    }

    // 延迟任务尚未执行时可能收到新的重配置。本次调用已经接管立即应用，
    // 因此必须取消旧回调，避免它随后使用过期配置再次修改显示状态。
    cancel_pending_display_retry();

    if (should_prepare_vdd) {
      const auto vdd_stage_result = apply_vdd_display_stage(*parsed_config, pending_vdd_.pre_vdd_devices, pending_vdd_.monitor_created);
      if (vdd_stage_result == vdd_stage_result_e::topology_failed) {
        restore_state_impl(revert_reason_e::config_cleanup);
        return {
          configure_result_t::result_e::topology_fail,
          "Sunshine could not apply the requested virtual display topology.",
          "Unlock the desktop, make sure Windows display settings are available, and try again."
        };
      }
      if (vdd_stage_result == vdd_stage_result_e::modes_failed) {
        BOOST_LOG(warning) << "VDD mode publication failed; cleaning up the prepared VDD state";
        restore_state_impl(revert_reason_e::config_cleanup);
        return {
          configure_result_t::result_e::modes_fail,
          "The virtual display did not publish the requested mode.",
          "Choose a resolution and refresh rate supported by the virtual display, or set resolution and FPS to Auto."
        };
      }
    }

    auto apply_result = settings.apply_config(*parsed_config, session, pending_vdd_.initial_topology, pending_vdd_.monitor_created);
#ifdef _WIN32
    if (intent.privacy_artwork && apply_result.result == settings_t::apply_result_t::result_e::modes_fail &&
        (parsed_config->resolution || parsed_config->refresh_rate)) {
      // A monitor need not offer the client's mode. Cover it at its current mode instead of refusing the stream.
      BOOST_LOG(warning) << "The physical display rejected the requested mode; keeping its current mode for the privacy artwork stream";
      parsed_config->resolution.reset();
      parsed_config->refresh_rate.reset();
      apply_result = settings.apply_config(*parsed_config, session, pending_vdd_.initial_topology, pending_vdd_.monitor_created);
    }
#endif
    if (apply_result) {
      auto result = make_apply_configure_result(apply_result);
      timer->setup_timer(nullptr);
      pending_vdd_.clear(should_prepare_vdd);
#ifdef _WIN32
      if (protect_topology) {
        const auto mode = intent.privacy_artwork ? physical_screen_mode_e::artwork : physical_screen_mode_e::off;
        if (mode == physical_screen_mode_e::off &&
            get_current_topology() != active_topology_t { { parsed_config->device_id } }) {
          restore_state_impl(revert_reason_e::config_cleanup);
          return { configure_result_t::result_e::topology_fail,
            "Windows did not confirm that only the virtual display is active.",
            "Check the console display layout and reconnect." };
        }
        const auto &display_id = parsed_config->device_id;
        std::string failure;
        if (!display_id.empty()) result.privacy_lease = start_physical_screen_session(mode, display_id, config.vdd_privacy_image, failure);
        if (!result.privacy_lease) {
          restore_state_impl(revert_reason_e::config_cleanup);
          return { configure_result_t::result_e::privacy_screen_fail,
            display_id.empty() ? "No capture display was selected for physical screen mode." : std::move(failure), {} };
        }
        result.privacy_display_id = display_id;
        privacy_display_id_ = display_id;
      }
      if (vulkan_hdr_bridge_requested) {
        if (!platf::vulkan_hdr_bridge::enable_for_vdd_hdr_session()) {
          BOOST_LOG(warning) << "Vulkan HDR bridge validation or registration failed; continuing without the workaround";
        }
      }
      else {
        platf::vulkan_hdr_bridge::disable();
      }
#endif
      return result;
    }

    auto configure_result = make_apply_configure_result(apply_result);
    if (apply_result.result == settings_t::apply_result_t::result_e::modes_fail ||
        apply_result.result == settings_t::apply_result_t::result_e::hdr_states_fail) {
      configure_result.cleanup_on_failure = true;
      BOOST_LOG(warning) << "Display mode/HDR configuration failed; deferring cleanup so startup can probe the current display state";
      return configure_result;
    }

    restore_state_impl(revert_reason_e::config_cleanup);
    return configure_result;
  }

#ifdef _WIN32
  std::shared_ptr<std::atomic_bool>
  session_t::start_physical_screen_session(physical_screen_mode_e mode, const std::string &device_id, const std::string &image, std::string &failure) {
    // Tickets can expire under the RTSP registry lock. Restore off the releasing thread.
    auto lease = privacy_.begin(mode, [this](auto generation) {
      task_pool.push([this, generation]() {
        std::lock_guard lock { mutex };
        if (privacy_.owns(generation)) restore_state_impl();
      });
    });
    if (mode == physical_screen_mode_e::off) {
      return lease;
    }
    const auto on_failure = [this, generation = privacy_.generation(), weak = std::weak_ptr(lease)]() {
      auto live = weak.lock();
      if (!live || !live->exchange(false)) return;
      // A stale ANNOUNCE cannot start after this point. Keep the covers up until the active
      // streams have stopped; a queued callback cannot dismantle a subsequent session.
      BOOST_LOG(error) << "Physical privacy screen lost coverage; ending the protected stream";
      terminate_privacy_streams(generation, revert_reason_e::stream_ended);
    };

    const auto path = file_handler::path_from_utf8(SUNSHINE_ASSETS_DIR) / file_handler::path_from_utf8(image);
    if (auto started = platf::privacy_screen::start(device_id, path, on_failure); !started) {
      failure = std::move(started.error());
      BOOST_LOG(warning) << failure;
      privacy_.revoke();
      return {};
    }
    return lease;
  }

  void
  session_t::terminate_privacy_streams(std::uint64_t generation, revert_reason_e reason) {
    rtsp_stream::terminate_sessions_async_if(stream::session::stop_reason_e::host_terminate,
      [this, generation]() {
        std::lock_guard lock { mutex };
        return privacy_.owns(generation);
      },
      [this, generation, reason](bool terminated) {
        std::lock_guard lock { mutex };
        if (!terminated || !privacy_.owns(generation)) return;
        restore_state_impl(reason);
      });
  }

  void
  session_t::stop_privacy_screen() {
    if (!privacy_.configured()) return;
    privacy_.revoke();
    platf::privacy_screen::stop();
  }

  bool
  session_t::bind_privacy_screen(rtsp_stream::launch_session_t &session) {
    std::lock_guard lock { mutex };
    if (!privacy_.configured()) {
      // A stream without a lease may be sharing the host's ordinary desktop.
      // An explicit choice must establish (or join) a verified protected capture.
      if (session.privacy_lease || session.physical_screen_mode != physical_screen_mode_e::follow_host) return false;
      return !resolve_display_intent(config::video, session).privacy_artwork;
    }
    if (!privacy_.allows(session.physical_screen_mode)) return false;
    auto lease = privacy_.acquire();
    if (!lease || !lease->load() || (session.privacy_lease && session.privacy_lease != lease)) return false;
    session.privacy_lease = std::move(lease);
    session.use_vdd = privacy_.mode() == physical_screen_mode_e::off;
    session.env["SUNSHINE_CLIENT_USE_VDD"] = session.use_vdd ? "true" : "false";
    session.env["SUNSHINE_CLIENT_DISPLAY_NAME"] = privacy_display_id_;
    return true;
  }
#endif

  bool
  session_t::create_vdd_monitor(const std::string &client_name) {
    const vdd_utils::physical_size_t physical_size = vdd_utils::get_client_physical_size(client_name);
    // 复用模式使用固定标识符，否则使用客户端名称
    const std::string vdd_identifier = config::video.vdd_reuse ? "shared_vdd" : client_name;
    return vdd_utils::create_vdd_monitor(vdd_identifier, vdd_utils::hdr_brightness_t { 1000.0f, 0.001f, 1000.0f }, physical_size);
  }

  bool
  session_t::create_vdd_monitor_noninteractive() {
    return vdd_utils::create_vdd_monitor_noninteractive();
  }

  bool
  session_t::destroy_vdd_monitor() {
    current_vdd_client_id.clear();
    current_vdd_identifier.clear();
    current_vdd_device_id.clear();
    current_vdd_hdr_brightness.reset();
    return vdd_utils::destroy_vdd_monitor();
  }

  bool
  session_t::is_display_on() {
    return vdd_utils::is_display_on();
  }

  bool
  session_t::toggle_display_power() {
    return vdd_utils::toggle_display_power();
  }

  session_t::vdd_mode_update_e
  session_t::update_vdd_resolution(const parsed_config_t &config,
    const vdd_utils::VddSettings &vdd_settings,
    const std::string &vdd_device_id) {
    if (!config.resolution || !config.refresh_rate) {
      BOOST_LOG(debug) << "VDD session mode update skipped: resolution or refresh rate is not set";
      return vdd_mode_update_e::failed;
    }

    const auto new_setting = to_string(*config.resolution) + "@" + to_string(*config.refresh_rate);

    // 监视器不存在或即将重建时没有可检查的已发布模式，缓存过期会漏发命令，
    // 这条路径始终完整下发；沿用现有 monitor 时才允许命中缓存。
    bool allow_cached { !vdd_device_id.empty() };
    const auto setmodes_result = vdd_utils::set_vdd_session_mode(config, vdd_settings, allow_cached);
    switch (setmodes_result) {
      case vdd_utils::set_vdd_result::ok: {
        BOOST_LOG(info) << "VDD会话模式列表更新完成（未写入XML）: " << new_setting;
        const display_mode_t requested_mode { *config.resolution, *config.refresh_rate };
        if (!vdd_device_id.empty() && !vdd_utils::is_mode_advertised(vdd_device_id, requested_mode)) {
          // 请求模式未发布时缓存可能已过期：驱动在 Sunshine 运行期间被重置后，
          // 内存模式表会回退，而相同命令仍会命中缓存。本次准备强制重发完整
          // 命令并重新检查，仍缺失才重建监视器，让本次连接即可恢复请求模式。
          BOOST_LOG(info) << "The VDD does not advertise " << new_setting << "; resending the session mode list";
          if (vdd_utils::set_vdd_session_mode(config, vdd_settings, false) != vdd_utils::set_vdd_result::ok) {
            // 重发失败说明驱动当前不可用，重建出的显示器同样拿不到请求模式。
            // 保留现有显示器并清空缓存，下一次准备重新发送。
            BOOST_LOG(warning) << "Resending the VDD session mode list failed";
            vdd_utils::invalidate_session_mode_cache();
            return vdd_mode_update_e::failed;
          }
        }
        const bool mode_advertised =
          !vdd_device_id.empty() && vdd_utils::is_mode_advertised(vdd_device_id, requested_mode);
        if (vdd_device_id.empty() || mode_advertised) {
          // A monitor created below will publish both monitor and target mode
          // lists from the new in-memory settings. An existing monitor can
          // switch live when Windows already exposes the requested mode.
          if (!vdd_device_id.empty()) {
            BOOST_LOG(debug) << "VDD monitor already advertises " << new_setting << "; live mode switch is safe";
          }
          return vdd_mode_update_e::ready;
        }

        // IddCxMonitorUpdateModes2 refreshes target modes, but a live console
        // monitor can retain its old monitor-description modes. Recreate only
        // this monitor so Windows republishes the complete intersection and
        // builds a correctly sized swapchain producer.
        BOOST_LOG(info) << "VDD monitor does not advertise " << new_setting
                        << "; recreating the monitor through IOCTL";
        return vdd_mode_update_e::recreate_monitor;
      }
      case vdd_utils::set_vdd_result::failed:
        BOOST_LOG(error) << "VDD SETMODES IOCTL failed for " << new_setting;
        return vdd_mode_update_e::failed;
      case vdd_utils::set_vdd_result::invalid_config:
        BOOST_LOG(error) << "VDD session mode is invalid: " << new_setting;
        return vdd_mode_update_e::failed;
      case vdd_utils::set_vdd_result::interface_missing:
        BOOST_LOG(error) << "VDD SETMODES IOCTL is unavailable; install a current ZakoVDD build";
        return vdd_mode_update_e::failed;
    }

    return vdd_mode_update_e::failed;
  }

  session_t::vdd_stage_result_e
  session_t::prepare_vdd(parsed_config_t &config, const rtsp_stream::launch_session_t &session, boost::optional<device_info_map_t> &pre_vdd_devices, bool &monitor_created) {
    pre_vdd_devices.reset();
    monitor_created = false;

    const std::string current_client_id = get_client_id_from_session(session);
    const vdd_utils::hdr_brightness_t hdr_brightness {
      session.hdr_capabilities.max_nits,
      session.hdr_capabilities.min_nits,
      session.hdr_capabilities.max_full_frame_nits
    };
    BOOST_LOG(info) << "VDD HDR luminance source: " << hdr::to_string(session.hdr_target_source)
                    << " [max=" << hdr_brightness.max_nits
                    << ", min=" << hdr_brightness.min_nits
                    << ", max-full-frame=" << hdr_brightness.max_full_nits << "]";
    const vdd_utils::physical_size_t physical_size = vdd_utils::get_client_physical_size(session.client_name);

    if (config::video.capture == "vdd") {
      bool hardware_cursor_changed = false;
      if (vdd_utils::ensure_hardware_cursor_enabled_for_capture(&hardware_cursor_changed)) {
        if (hardware_cursor_changed) {
          BOOST_LOG(info) << "VDD hardware cursor export enabled; waiting for one-time driver reload";
          std::this_thread::sleep_for(1200ms);
        }
      }
      else {
        BOOST_LOG(warning) << "Failed to enable VDD hardware cursor export; cursor overlay and local synchronization may be unavailable";
      }
    }

    auto device_zako = display_device::find_device_by_friendlyname(ZAKO_NAME);

    std::string rebuild_old_vdd_id;
    const std::string vdd_identifier = config::video.vdd_reuse ? "shared_vdd" : current_client_id;
    const bool identity_changed = current_vdd_identifier != vdd_identifier;
    const bool hdr_capabilities_changed = !current_vdd_hdr_brightness ||
                                          (session.hdr_target_source == hdr::target_source_e::client_report ?
                                              !current_vdd_hdr_brightness->nearly_equal(hdr_brightness) :
                                              *current_vdd_hdr_brightness != hdr_brightness);

    // Reuse requires the same driver identity and HDR capabilities. The shared
    // identity stays constant across clients; changing shared/dedicated mode
    // must rebuild even when the client and brightness remain the same.
    const bool rebuild_identity = !device_zako.empty() && (identity_changed || hdr_capabilities_changed);
    if (rebuild_identity && config::video.vdd_keep_enabled && (!config.resolution || !config.refresh_rate)) {
      // A replacement monitor gets a new Windows mode. Preserve each unspecified
      // component of the active desktop before publishing modes or removing it.
      const auto topology = get_current_topology();
      if (topology.empty()) return vdd_stage_result_e::modes_failed;
      if (get_device_ids_from_topology(topology).contains(device_zako)) {
        const auto modes = get_current_display_modes({ device_zako });
        const auto old = modes.find(device_zako);
        if (old == modes.end()) return vdd_stage_result_e::modes_failed;
        if (!config.resolution) config.resolution = old->second.resolution;
        if (!config.refresh_rate) config.refresh_rate = old->second.refresh_rate;
        BOOST_LOG(info) << "Using " << to_string(*config.resolution) << "@" << to_string(*config.refresh_rate)
                        << " for the rebuilt persistent VDD";
      }
    }

    // SETMODES can also require a monitor replacement. Read the absolute
    // percentage while the old source is active, before publishing new modes.
    boost::optional<int> previous_scale;
    if (config::video.vdd_keep_enabled && !device_zako.empty() &&
        (rebuild_identity || (config.resolution && config.refresh_rate))) {
      if (const auto scale = w_utils::get_display_scale_info({}, device_zako)) {
        previous_scale = scale->current_scale_percent;
      }
    }

    std::string mode_rebuild_old_vdd_id;
    // Update VDD resolution configuration
    if (auto vdd_settings = vdd_utils::prepare_vdd_settings(config);
      config.resolution && config.refresh_rate) {
      // Publish before removing the old monitor so a rejected mode leaves it available.
      const auto mode_update = update_vdd_resolution(config, vdd_settings, rebuild_identity ? std::string {} : device_zako);
      if (mode_update == vdd_mode_update_e::failed) {
        return vdd_stage_result_e::modes_failed;
      }

      if (mode_update == vdd_mode_update_e::recreate_monitor) {
        mode_rebuild_old_vdd_id = device_zako;
        if (!vdd_utils::destroy_vdd_monitor()) {
          BOOST_LOG(error) << "Failed to destroy the VDD monitor for an IOCTL mode-list rebuild";
          return vdd_stage_result_e::create_failed;
        }
        if (!wait_for_vdd_device_departure(5, 100ms, 1000ms)) {
          // The driver has already removed its monitor object synchronously.
          // Continue with recreation so a delayed Windows device-interface
          // update cannot leave a headless host without a recovery attempt.
          BOOST_LOG(warning) << "VDD monitor departure is not visible yet; continuing the IOCTL rebuild";
        }
        device_zako.clear();
      }
    }

    if (rebuild_identity) {
      BOOST_LOG(info) << "Rebuilding VDD to refresh session identity or HDR luminance capabilities"
                      << " (identity: " << current_vdd_identifier << " -> " << vdd_identifier
                      << ", HDR capabilities changed: " << hdr_capabilities_changed << ")";
      const auto old_vdd_id = device_zako;
      if (!destroy_vdd_monitor()) return vdd_stage_result_e::create_failed;
      device_zako.clear();
      rebuild_old_vdd_id = old_vdd_id;

      if (!config::video.vdd_keep_enabled) {
        BOOST_LOG(debug) << "从initial拓扑中移除VDD: " << old_vdd_id;
        settings.remove_vdd_from_initial_topology(old_vdd_id);
      }

      std::this_thread::sleep_for(500ms);
    }

    // Create VDD device if not present
    if (device_zako.empty()) {
      // 在创建 VDD 之前捕获物理显示器快照
      // 此时无 VDD 存在（新建 or 重建后已销毁），物理屏应处于正常状态
      pre_vdd_devices = display_device::enum_available_devices();
      BOOST_LOG(info) << "已保存pre-VDD设备列表: " << display_device::to_string(*pre_vdd_devices);

      BOOST_LOG(info) << "创建虚拟显示器...";
      // 共享模式使用固定标识符；独立模式则使用当前客户端标识符创建显示器。
      if (!vdd_utils::create_vdd_monitor(vdd_identifier, hdr_brightness, physical_size)) {
        BOOST_LOG(error) << "VDD monitor creation command failed";
        return vdd_stage_result_e::create_failed;
      }
      monitor_created = true;
      std::this_thread::sleep_for(200ms);
    }

    // Wait for device to be ready
    if (!wait_for_vdd_device(device_zako, 5, 200ms, 1000ms)) {
      // 优先走 IOCTL DESTROY/CREATE 干净路径：driver 内部会调
      // IddCxMonitorDeparture，PnP 数据库里不会留 phantom monitor。
      // 历史上这里曾用 vdd_utils::disable_enable_vdd()，等同于 DevManView
      // /disable_enable 强拔 adapter，会留 CM_PROB_PHANTOM monitor，下一次
      // CREATEMONITOR 用新 GUID 会与 phantom 同 HardwareId 冲突，监视器永远attach 不上。
      BOOST_LOG(error) << "VDD设备初始化失败，尝试通过 IOCTL DESTROY+CREATE 恢复";
      vdd_utils::destroy_vdd_monitor();
      std::this_thread::sleep_for(500ms);

      if (!try_recover_vdd_device(current_client_id, session.client_name, hdr_brightness, device_zako)) {
        BOOST_LOG(error) << "VDD设备最终初始化失败";

        // last-resort：只有 IOCTL 通路彻底死掉才动 adapter，因为
        // disable_enable_vdd() 必然会留 phantom monitor（清理需要 SetupAPI
        // 工具函数，留作后续 PR）。
        if (!vdd_ioctl::ping()) {
          BOOST_LOG(warning) << "VDD IOCTL ping 失败，driver 可能已死；last-resort disable/enable adapter（注意会留 phantom monitor）";
          vdd_utils::disable_enable_vdd();
        }
        else {
          BOOST_LOG(warning) << "VDD IOCTL 仍可用，跳过 disable/enable，避免制造 phantom monitor";
        }
        return vdd_stage_result_e::create_failed;
      }
      // 恢复流程同样新建了 monitor
      monitor_created = true;
    }

    if (device_zako.empty()) {
      return vdd_stage_result_e::create_failed;
    }

    if (rebuild_identity || !mode_rebuild_old_vdd_id.empty()) {
      config.inherited_vdd_scale_percent = previous_scale;
    }

    if (!mode_rebuild_old_vdd_id.empty() && mode_rebuild_old_vdd_id != device_zako) {
      BOOST_LOG(info) << "Replacing VDD ID after mode-list rebuild: "
                      << mode_rebuild_old_vdd_id << " -> " << device_zako;
      settings.replace_vdd_id(mode_rebuild_old_vdd_id, device_zako);
#ifdef _WIN32
      rotations.replace_vdd(mode_rebuild_old_vdd_id, device_zako, session.display_request_alive);
#endif
    }

    if (!rebuild_old_vdd_id.empty() && rebuild_old_vdd_id != device_zako) {
      BOOST_LOG(info) << "Replacing VDD ID after client or HDR capability rebuild: "
                      << rebuild_old_vdd_id << " -> " << device_zako;
      settings.replace_vdd_id(rebuild_old_vdd_id, device_zako);
#ifdef _WIN32
      rotations.replace_vdd(rebuild_old_vdd_id, device_zako, session.display_request_alive);
#endif
    }

    if (!original_output_name) {
      original_output_name = config::video.output_name;
      BOOST_LOG(debug) << "保存原始 output_name: " << *original_output_name;
    }

    // Update configuration and state
    config.device_id = device_zako;
    config::video.output_name = device_zako;
    current_vdd_client_id = current_client_id;
    current_vdd_identifier = vdd_identifier;
    current_vdd_device_id = device_zako;
    current_vdd_hdr_brightness = hdr_brightness;
    BOOST_LOG(info) << "成功配置VDD设备: " << device_zako;

    return vdd_stage_result_e::ready;
  }

  void
  session_t::restore_state(bool shutting_down, privacy_session_t::lease_t releasing) {
    std::lock_guard lock { mutex };
    // The final lease queues a restore that checks generation under this mutex.
    // Revoke that generation synchronously before the callback can run.
    releasing.reset();
#ifdef _WIN32
    // A failed parallel launch or a departing client does not own another ticket's covers.
    if (!shutting_down && privacy_.acquire()) return;
    if (shutting_down) rotations.shutdown();
#endif
    restore_state_impl();
  }

  void
  session_t::restore_state_if_no_session_starting(bool configured_only) {
    std::lock_guard lock { mutex };
    // An idle tray click must not run startup cleanup on a manually created VDD.
    if (configured_only && !current_use_vdd.has_value()) return;
#ifdef _WIN32
    if (privacy_.acquire()) {
      if (!rotations.restore_finished(w_utils::rotation_by_id)) retry_rotations();
      return;
    }
#endif
    if (rtsp_stream::session_starting()) {
#ifdef _WIN32
      if (!rotations.restore_finished(w_utils::rotation_by_id)) retry_rotations();
#endif
      defer_restore();
      // The last preparation may have missed our request. Retry off the RTSP loop.
      if (!rtsp_stream::session_busy()) rtsp_stream::restore_deferred_display_state_async();
      return;
    }
    restore_state_impl();
  }

  void
  session_t::defer_restore(std::string stopped_instance) {
    auto request = std::make_shared<const std::string>(std::move(stopped_instance));
    auto pending = deferred_restore_.load();
    // A stale ticket must never narrow an ordinary session's restore request.
    while (!pending || !pending->empty()) {
      if (deferred_restore_.compare_exchange_weak(pending, request)) return;
    }
  }

  void
  session_t::restore_state_if_deferred() {
    auto request = deferred_restore_.load();
    if (!request) return;

    // Match launch lock order. Only the background worker waits for the application.
    std::unique_lock<std::recursive_mutex> owner;
    if (!request->empty()) {
      owner = proc::proc.lock_stopped_instance(*request);
      if (!owner) {
        deferred_restore_.compare_exchange_strong(request, nullptr);
        return;
      }
    }

    std::lock_guard lock { mutex };
    if (deferred_restore_.load() != request) return;
#ifdef _WIN32
    if (privacy_.acquire()) return;
#endif
    if (rtsp_stream::session_busy()) return;
    restore_state_impl();
  }

  void
  session_t::cancel_deferred_restore() {
    deferred_restore_.store(nullptr);
  }

#ifdef _WIN32
  void
  session_t::revoke_privacy_tickets() {
    std::lock_guard lock { mutex };
    if (auto lease = privacy_.acquire()) lease->store(false);
  }
#endif

  session_t::vdd_context_t
  session_t::vdd_context() {
    std::lock_guard lock { mutex };
    if (current_vdd_identifier != current_vdd_client_id) return {};
    return { current_vdd_client_id, current_vdd_device_id };
  }

  session_t::reset_result_e
  session_t::reset_persistence() {
    std::lock_guard lock { mutex };
#ifdef _WIN32
    // The live stream still owns this layout; dropping its restore baseline would strand it.
    if (privacy_.configured()) {
      if (auto lease = privacy_.acquire()) lease->store(false);
      terminate_privacy_streams(privacy_.generation(), revert_reason_e::persistence_reset);
      return reset_result_e::pending;
    }
    // A previous session may still be waiting for Windows to accept the saved layout.
    // The restore path removes that baseline only after a successful revert.
    if (settings.load_privacy_baseline()) {
      restore_state_impl(revert_reason_e::persistence_reset);
      return pending_restore_ ? reset_result_e::pending : reset_result_e::completed;
    }
    auto resume_rotation = util::fail_guard([this]() {
      if (!rotations.resume(w_utils::rotation_by_id)) retry_rotations();
    });
    if (!rotations.suspend(w_utils::rotation_by_id)) {
      BOOST_LOG(warning) << "Cannot reset display settings while a temporary rotation is inaccessible";
      return reset_result_e::blocked;
    }
#endif
    settings.reset_persistence();
    cancel_deferred_restore();
    stop_timer_and_clear_vdd_state();
    current_vdd_client_id.clear();
    return reset_result_e::completed;
  }

  void
  session_t::restore_state_impl(revert_reason_e reason) {
    cancel_deferred_restore();
#ifdef _WIN32
    const auto remove_session_monitor = [this, reason](const std::string &id) {
      // destroy_vdd_monitor clears the identity even if removal fails.
      const bool owned = current_use_vdd.value_or(false) && id == current_vdd_device_id;
      if (!destroy_vdd_monitor()) return false;
      rotations.forget(id);
      return owned && reason == revert_reason_e::stream_ended;
    };
    const auto maintain = [] {
      if (!config::video.vdd_keep_enabled && !mail::man->event<bool>(mail::shutdown)->peek() &&
          !w_utils::is_current_session_rdp()) {
        vdd_ioctl::restart_idle_adapter(rtsp_stream::session_starting_or_active);
      }
    };
    stop_privacy_screen();
    // Stop exposing the implicit layer before changing HDR state or removing
    // the VDD. The layer itself is pass-through, but registration must remain
    // scoped to the stream that requested HDR on a Zako display.
    platf::vulkan_hdr_bridge::disable();
    if (settings.load_privacy_baseline()) {
      // During exclusive capture the VDD can be the only active Windows path.
      // Removing it first can leave CCD with no active source from which to restore.
      const auto revert = [this, reason, remove_session_monitor, maintain]() {
        if (settings.is_changing_settings_going_to_fail() || !revert_display_settings(reason)) return false;
        if (!config::video.vdd_keep_enabled) {
          const auto vdd = find_device_by_friendlyname(ZAKO_NAME);
          const auto active = get_device_ids_from_topology(get_current_topology());
          if (!vdd.empty() && !active.empty() && !active.contains(vdd)) {
            if (remove_session_monitor(vdd)) maintain();
          }
        }
        return true;
      };
      if (revert()) {
        stop_timer_and_clear_vdd_state();
      }
      else {
        pending_restore_ = true;
        timer->setup_timer([this, revert]() {
          if (!pending_restore_) return true;
          if (!revert()) return false;
          pending_restore_ = false;
          clear_vdd_state();
          return true;
        });
      }
      return;
    }
#endif

    // 普通显示配置保留原有 VDD 清理流程。
    const auto vdd_id = display_device::find_device_by_friendlyname(ZAKO_NAME);
    // 常驻模式：只影响 VDD 是否销毁，不影响拓扑恢复
    const bool is_keep_enabled = config::video.vdd_keep_enabled;
    const auto protect_headless = [&](bool restoring_layout) {
      return config::video.vdd_headless_create_enabled &&
             vdd_utils::keep_headless_monitor(enum_available_devices(), vdd_id, restoring_layout);
    };

    // 如果没有会话配置过（current_use_vdd 为 nullopt），说明：
    // 1. 程序刚启动进行崩溃恢复（init() 调用）
    // 2. 或者上一次会话已经正常结束且清理了状态
    // 此时不需要恢复拓扑（没有拓扑被修改过），只需要清理可能残留的 VDD
    if (!current_use_vdd.has_value()) {
#ifdef _WIN32
      if (!rotations.restore_finished(w_utils::rotation_by_id)) retry_rotations();
#endif
      BOOST_LOG(debug) << " 无会话配置（current_use_vdd=nullopt），仅执行 VDD 清理";

      // A second restore can still see the monitor retained by this process.
      // Keep startup cleanup of an unknown leftover unchanged.
      if (!vdd_id.empty() && !is_keep_enabled && !(vdd_id == current_vdd_device_id && protect_headless(false))) {
        if (settings.has_persistent_data()) {
          BOOST_LOG(info) << "非常驻模式，销毁残留 VDD";
        }
        else {
          BOOST_LOG(info) << "检测到异常残留的 VDD（无 persistent_data），清理 VDD";
        }
        destroy_vdd_monitor();
        std::this_thread::sleep_for(1000ms);
      }

      // 无头主机自动创建检查
      if (reason == revert_reason_e::stream_ended && config::video.vdd_headless_create_enabled) {
        auto devices = display_device::enum_available_devices();
        if (devices.empty()) {
          BOOST_LOG(info) << "无头主机检测：未找到显示设备，自动创建基地显示器";
          create_vdd_monitor("");
          constexpr int max_attempts = 5;
          constexpr auto wait_time = std::chrono::milliseconds(233);
          for (int i = 0; i < max_attempts && !is_display_on(); ++i) {
            std::this_thread::sleep_for(wait_time);
          }
        }
      }

      stop_timer_and_clear_vdd_state();
      return;
    }

    // 以下逻辑仅在有会话配置时执行（current_use_vdd 有值）
    const bool is_vdd_mode = *current_use_vdd;

    // 获取当前有效的配置模式
    // VDD模式：从统一值映射到 vdd_prep
    // 普通模式：从统一值映射到 device_prep
    const auto display_prep = current_device_prep.value_or(
      static_cast<parsed_config_t::device_prep_e>(config::video.display_device_prep));
    const auto vdd_prep = current_vdd_prep.value_or(
      parsed_config_t::to_vdd_prep(display_prep));
    const auto device_prep = is_vdd_mode ? display_prep : parsed_config_t::to_physical_device_prep(display_prep);

    // 判断是否是无操作模式（会话配置了 no_operation，意味着拓扑从未被修改过）
    // VDD模式看 vdd_prep，普通模式看 device_prep
    const bool is_no_operation = is_vdd_mode ? (vdd_prep == parsed_config_t::vdd_prep_e::no_operation) : (device_prep == parsed_config_t::device_prep_e::no_operation);

    BOOST_LOG(debug) << "restore_state_impl 决策参数:"
                     << " is_vdd_mode=" << is_vdd_mode
                     << " vdd_prep=" << static_cast<int>(vdd_prep)
                     << " device_prep=" << static_cast<int>(device_prep)
                     << " is_no_operation=" << is_no_operation;

    // 检查 apply_config 是否曾成功执行（persistent_data 是否存在）
    const bool has_persistent = settings.has_persistent_data();

#ifdef _WIN32
    bool removed_session_monitor = false;
#endif
    // 立即执行完整 restore
    // VDD 销毁逻辑
    if (!vdd_id.empty()) {
      bool should_destroy = false;

      // 判断1：常驻模式 - 保留VDD
      if (is_keep_enabled) {
        BOOST_LOG(debug) << "常驻模式，保留VDD";
      }
      // 判断2：非常驻模式 - 销毁VDD（无论是否是无操作模式）
      else if (has_persistent) {
        BOOST_LOG(info) << "非常驻模式，销毁VDD";
        should_destroy = true;
      }
      // 判断3：无persistent_data - apply_config 从未执行成功（如锁屏中退出串流）
      else {
        BOOST_LOG(info) << "apply_config 未执行（无persistent_data），销毁VDD并跳过拓扑恢复";
        should_destroy = true;
      }

      // 无头主机保护：仅在无头模式开启（vdd_headless_create_enabled）时生效，
      // 如果销毁后会变成无头（VDD 是唯一显示设备），跳过销毁，
      // 避免无意义的销毁+重建循环（device ID 变化导致 persistent_data 失效）。
      if (should_destroy && protect_headless(has_persistent)) {
        BOOST_LOG(info) << "无头主机检测：保留 VDD 以免丢失显示输出";
        should_destroy = false;
      }

      if (should_destroy) {
#ifdef _WIN32
        removed_session_monitor = remove_session_monitor(vdd_id);
#else
        destroy_vdd_monitor();
#endif
        std::this_thread::sleep_for(1000ms);
      }
    }

#ifdef _WIN32
    // A removed VDD no longer needs a mode switch. Persistent, physical and
    // headless-protected displays still need cleanup even without a layout.
    if (!rotations.restore_finished(w_utils::rotation_by_id)) retry_rotations();
#endif
    // 如果 apply_config 从未执行成功，拓扑从未被修改过，不需要恢复
    if (!has_persistent) {
      BOOST_LOG(info) << "apply_config 从未执行成功，跳过拓扑恢复";
      settings.release_audio_sink();
      stop_timer_and_clear_vdd_state();
#ifdef _WIN32
      if (removed_session_monitor) maintain();
#endif
      return;
    }

    // 添加诊断日志
    const bool settings_will_fail = settings.is_changing_settings_going_to_fail();
    BOOST_LOG(debug) << "Checking if reverting settings will fail: " << settings_will_fail;

    // VDD生命周期已在上面的逻辑中决定（销毁或保留），通知revert_settings不要再处理VDD销毁
    if (!settings_will_fail && revert_display_settings(reason)) {
      stop_timer_and_clear_vdd_state();
#ifdef _WIN32
      if (removed_session_monitor) maintain();
#endif
    }
    else {
      // 无法立即恢复，添加任务到解锁队列
      BOOST_LOG(warning) << "无法立即恢复显示设置";

      // 设置待恢复标志
      pending_restore_ = true;

      // 添加恢复任务（自动处理锁屏检查和立即执行）
      SessionEventListener::add_unlock_task([this, reason]() {
        // Serialize the restore itself with configure_display. A successful unlock
        // check must not let an old callback undo the next client's covered layout.
        std::lock_guard lock { mutex };
        if (!pending_restore_) {
          BOOST_LOG(info) << "恢复操作已取消，跳过";
          return;
        }

        if (!settings.is_changing_settings_going_to_fail() && revert_display_settings(reason)) {
          stop_timer_and_clear_vdd_state();
          return;
        }

        BOOST_LOG(warning) << "解锁后显示设置尚未恢复，稍后重试";
        start_polling_restore(reason);
      });
    }
  }

  bool
  session_t::revert_display_settings(revert_reason_e reason) {
#ifdef _WIN32
    auto resume_rotation = util::fail_guard([this]() {
      if (!rotations.resume(w_utils::rotation_by_id)) retry_rotations();
    });
    return rotations.revert_layout(w_utils::rotation_by_id, [this, reason](bool allow_modes) {
      return settings.revert_settings(reason, true, allow_modes);
    });
#else
    return settings.revert_settings(reason, true);
#endif
  }

  void
  session_t::start_polling_restore(revert_reason_e reason) {
    timer->setup_timer([this, reason, attempts_left = 20]() mutable {
      if (!pending_restore_) return true;

      if (!settings.is_changing_settings_going_to_fail() && revert_display_settings(reason)) {
        pending_restore_ = false;
        clear_vdd_state();
        return true;
      }

      if (--attempts_left == 0) {
        // Stop polling, but keep the pending layout for the next restore or reconfiguration.
        BOOST_LOG(warning) << "显示恢复重试已达上限，保留待恢复状态";
        return true;
      }
      return false;
    });
  }

  session_t::session_t():
      timer { std::make_unique<StateRetryTimer>(mutex) } {
  }
}  // namespace display_device
