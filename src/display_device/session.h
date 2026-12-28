#pragma once

// standard includes
#include <mutex>
#include <atomic>
#include <optional>
#include <string>
// local includes
#include "deferred_restore.h"
#include "settings.h"
#include "privacy_session.h"
#include "vdd_utils.h"

namespace display_device {

  /**
   * @brief A singleton class for managing the display device configuration for the whole Sunshine session.
   *
   * This class is meant to be an entry point for applying the configuration and reverting it later
   * from within the various places in the Sunshine's source code.
   *
   * It is similar to settings_t and is more or less a wrapper around it.
   * However, this class ensures thread-safe usage for the methods and additionally
   * performs automatic cleanups.
   *
   * @note A lazy-evaluated, correctly-destroyed, thread-safe singleton pattern is used here (https://stackoverflow.com/a/1008289).
   */
  class session_t {
  public:
    /**
     * @brief A class that uses RAII to perform cleanup when it's destroyed.
     * @note The deinit_t usage pattern is used here instead of the session_t destructor
     *       to expedite the cleanup process in case of Sunshine termination.
     * @see session_t::init()
     */
    class deinit_t {
    public:
      /**
       * @brief A destructor that restores (or tries to) the initial state.
       */
      virtual ~deinit_t();
    };

    /**
     * @brief Get the singleton instance.
     * @returns Singleton instance for the class.
     *
     * EXAMPLES:
     * ```cpp
     * session_t& session { session_t::get() };
     * ```
     */
    static session_t &
    get();

    /**
     * @brief Initialize the singleton and perform the initial state recovery (if needed).
     * @param skip_recovery Leave the recovery out (the safe mode after repeated failed starts, src/gpu_driver_guard.h): it reads the display stack, and a call
     *                      into the graphics driver that does not return has held the start up before. The next normal start, or the end of the next stream, restores.
     * @returns A deinit_t instance that performs cleanup when destroyed.
     * @see deinit_t
     *
     * EXAMPLES:
     * ```cpp
     * const auto session_guard { session_t::init() };
     * ```
     */
    static std::unique_ptr<deinit_t>
    init(bool skip_recovery = false);

    /**
     * @brief Result of trying to prepare display settings for a stream.
     */
    struct configure_result_t {
      enum class result_e {
        success,
        deferred_retry,
        baseline_pending,  // Exclusive layout has not been prepared. Do not probe yet.
        vdd_not_installed,
        vdd_unavailable,
        vdd_create_failed,
        parse_fail,
        privacy_screen_fail,
        topology_fail,
        primary_display_fail,
        modes_fail,
        hdr_states_fail,
        file_save_fail,
        revert_fail
      };

      bool retryable() const {
        return result == result_e::deferred_retry || result == result_e::baseline_pending;
      }

      bool can_probe() const {
        return result == result_e::success || result == result_e::deferred_retry;
      }

      explicit
      operator bool() const {
        return can_probe();
      }

      result_e result;
      std::string message;
      std::string hint;
      bool cleanup_on_failure { false };
      std::shared_ptr<std::atomic_bool> privacy_lease {};
      std::string privacy_display_id; /**< The display captured under the privacy lease. */
    };

    /**
     * @brief Configure the display device based on the user configuration and the session information.
     *
     * Upon failing to completely apply configuration, the applied settings will be reverted.
     * Or, in some cases, we will keep retrying even when the stream has already started as there
     * is no possibility to apply settings before the stream start.
     *
     * @param config User's video related configuration.
     * @param session Session information.
     * @returns A result describing whether the display configuration was applied, deferred,
     *          or failed. Callers may continue with the stream when appropriate.
     *
     * EXAMPLES:
     * ```cpp
     * const std::shared_ptr<rtsp_stream::launch_session_t> launch_session; // Assuming ptr is properly initialized
     * const config::video_t &video_config { config::video };
     *
     * const auto result = session_t::get().configure_display(video_config, *launch_session);
     * ```
     */
    configure_result_t
    configure_display(const config::video_t &config, const rtsp_stream::launch_session_t &session, bool is_reconfigure = false, const display_intent_t *resolved_intent = nullptr);

#ifdef _WIN32
    // Bind additional clients to the same protected capture until their tickets/streams end.
    bool
    bind_privacy_screen(rtsp_stream::launch_session_t &session);
#endif

    /**
     * @brief Revert the display configuration and restore the previous state.
     * @note This method automatically loads the persistence (if any) from the previous Sunshine session.
     * @note In case the state could not be restored, it will be retried again in X seconds
     *       (repeating indefinitely until success or until persistence is reset).
     *
     * EXAMPLES:
     * ```cpp
     * const std::shared_ptr<rtsp_stream::launch_session_t> launch_session; // Assuming ptr is properly initialized
     * const config::video_t &video_config { config::video };
     *
     * const auto result = session_t::get().configure_display(video_config, *launch_session);
     * if (result) {
     *   // Wait for some time
     *   session_t::get().restore_state();
     * }
     * ```
     */
    void
    restore_state(bool shutting_down = false, privacy_session_t::lease_t releasing = {});
#ifdef _WIN32
    void revoke_privacy_tickets();
#endif

    /**
     * @brief Restore the display state unless a stream is on its way: an NVHTTP launch or resume in
     *        preparation, or a ticket awaiting its RTSP handshake, owns the display from its first
     *        display step and configures it next, so a restore now would undo its work. The request is
     *        kept until that stream gives up (restore_state_if_deferred) or ends as a paused
     *        application (cancel_deferred_restore). The check and the restore run under the session
     *        mutex, as the configuration does.
     * @see restore_state for the description.
     */
    void
    restore_state_if_no_session_starting();

    /**
     * @brief Complete a display restore that was deferred while a session was starting,
     *        if no session is starting, active or still being joined anymore.
     */
    void
    restore_state_if_deferred();

    // Called while HTTP preparation still owns the display, before ticket publication.
    void watch_exclusive_handshake();

    // Publication failed (HTTP rolls back), or a video session took ownership.
    void cancel_handshake_restore() { deferred_restore_.cancel_handshake(); }

    /// Remember a prepared display even if another ticket still prevents restoration.
    void
    defer_restore(std::string stopped_instance = {});

    bool
    has_deferred_restore() const {
      return deferred_restore_.load() != nullptr;
    }

    /**
     * @brief Drop a deferred display restore: the application stays paused on the streaming layout,
     *        and a restore deferred by an earlier cancel must not undo it later. It does not take the
     *        session mutex, which a configuration or a restore can hold for seconds.
     */
    void
    cancel_deferred_restore();

    /**
     * @brief Reset the persistence and currently held initial display state.
     *
     * This is normally used to get out of the "broken" state where the algorithm wants
     * to restore the initial display state and refuses start the stream in most cases.
     *
     * This could happen if the display is no longer available or the hardware was changed
     * and the device ids no longer match.
     *
     * The user then accepts that Sunshine is not able to restore the state and "agrees" to
     * do it manually.
     *
     * @returns True once persistence is cleared and retries have stopped.
     *
     * EXAMPLES:
     * ```cpp
     * const std::shared_ptr<rtsp_stream::launch_session_t> launch_session; // Assuming ptr is properly initialized
     * const config::video_t &video_config { config::video };
     *
     * const auto result = session_t::get().configure_display(video_config, *launch_session);
     * if (!result) {
     *   // Wait for user to decide what to do
     *   const bool user_wants_reset { true };
     *   if (user_wants_reset) {
     *     session_t::get().reset_persistence();
     *   }
     * }
     * ```
     */
    bool
    reset_persistence();

    /**
     * @brief Create VDD monitor
     * @param client_name 客户端名称，用于驱动识别客户端并启动对应的显示器
     */
    bool
    create_vdd_monitor(const std::string &client_name = "");

    /**
     * Create a VDD without displaying Core UI. Intended for tray providers.
     */
    bool
    create_vdd_monitor_noninteractive();

    /**
     * @brief Destroy VDD monitor
     */
    bool
    destroy_vdd_monitor();

    /**
     * @brief Toggle display power
     */
    bool
    toggle_display_power();

    /**
     * @brief Check if display is on
     */
    bool
    is_display_on();

    struct vdd_context_t {
      std::string client_id;
      std::string device_id;
    };

    /** A synchronized identity snapshot; friendly names cannot establish ownership. */
    vdd_context_t
    vdd_context();

    /**
     * @brief A deleted copy constructor for singleton pattern.
     * @note Public to ensure better error message.
     */
    session_t(session_t const &) = delete;

    /**
     * @brief A deleted assignment operator for singleton pattern.
     * @note Public to ensure better error message.
     */
    void
    operator=(session_t const &) = delete;

  private:
    /**
     * @brief A class for retrying to set/reset state.
     *
     * This timer class spins a thread which is mostly sleeping all the time, but can be
     * configured to wake up every X seconds.
     *
     * It is tightly synchronized with the session_t class via a shared mutex to ensure
     * that stupid race conditions do not happen where we successfully apply settings
     * for them to be reset by the timer thread immediately.
     */
    class StateRetryTimer;

    enum class vdd_mode_update_e {
      ready,
      recreate_monitor,
      failed,
    };

    enum class vdd_stage_result_e {
      ready,
      create_failed,
      topology_failed,
      modes_failed,
    };

    struct pending_vdd_context_t {
      boost::optional<active_topology_t> initial_topology;
      boost::optional<device_info_map_t> pre_vdd_devices;
      bool monitor_created = false; /**< 新建或重建后尚未成功应用过显示配置的 VDD monitor，含恢复重建。 */

      /**
       * 清除拓扑和快照。新建标记只在 VDD 显示配置成功应用时一并清除，
       * RDP 跳过、会话清理和物理显示配置都不消费它。
       * @param vdd_configuration_applied 本次是否成功应用了 VDD 的显示配置。
       */
      void
      clear(bool vdd_configuration_applied) {
        const bool keep_monitor_created { monitor_created && !vdd_configuration_applied };
        initial_topology.reset();
        pre_vdd_devices.reset();
        monitor_created = keep_monitor_created;
      }
    };

    /**
     * @brief A private constructor to ensure the singleton pattern.
     * @note Cannot be defaulted in declaration because of forward declared StateRetryTimer.
     */
    explicit session_t();

#ifdef _WIN32
    privacy_session_t privacy_;
    std::string privacy_display_id_; /**< Display captured by the current privacy session. */

    std::shared_ptr<std::atomic_bool>
    start_physical_screen_session(physical_screen_mode_e mode, const std::string &device_id, const std::string &image, std::string &failure);

    // Called under mutex by both stream and tray display owners.
    bool
    release_pending_vdd_cleanup();

    void
    stop_privacy_screen();

    void
    terminate_privacy_streams(std::uint64_t generation, revert_reason_e reason);
#endif

    /**
     * @brief An implementation of `restore_state` without a mutex lock.
     * @param reason The reason for reverting settings, used to determine appropriate cleanup behavior.
     * @see restore_state for the description.
     */
    void
    restore_state_impl(revert_reason_e reason = revert_reason_e::stream_ended);

    /**
     * @brief Start polling mechanism as fallback when CCD API is temporarily unavailable.
     * @param reason The reason for reverting settings.
     */
    void
    start_polling_restore(revert_reason_e reason);

    /**
     * @brief 执行依赖可访问交互式 Windows 会话的 VDD 显示操作。
     */
    static vdd_stage_result_e
    apply_vdd_display_stage(const parsed_config_t &config, const boost::optional<device_info_map_t> &pre_vdd_devices, bool monitor_created);

    settings_t settings; /**< A class for managing display device settings. */
    std::mutex mutex; /**< A mutex for ensuring thread-safety. */
    std::string current_vdd_client_id; /**< Current client ID associated with VDD monitor. */
    std::string current_vdd_identifier; /**< Identity passed to the driver when creating this monitor. */
    std::string current_vdd_device_id;
    std::optional<vdd_utils::hdr_brightness_t> current_vdd_hdr_brightness; /**< HDR capabilities currently programmed into VDD. */
    std::optional<std::string> original_output_name; /**< Original output_name, including Auto (empty), before selecting a VDD. */
    boost::optional<parsed_config_t::device_prep_e> current_device_prep; /**< Current device preparation mode, respecting client overrides. */
    boost::optional<parsed_config_t::vdd_prep_e> current_vdd_prep; /**< Current VDD preparation mode for VDD mode sessions. */
    boost::optional<bool> current_use_vdd; /**< Whether current session is using VDD mode. */
    pending_vdd_context_t pending_vdd_; /**< 在显示配置成功或清理前保留的 VDD 创建基线。 */
    bool pending_restore_ = false; /**< Flag indicating if there is a pending restore settings operation waiting for unlock. */
    bool exclusive_vdd_prepared_ = false;  // Excludes RDP sessions that skip the topology change.
    deferred_restore_t deferred_restore_;

    /**
     * @brief An instance of StateRetryTimer.
     * @warning MUST BE declared after the settings and mutex members to ensure proper destruction order!.
     */
    std::unique_ptr<StateRetryTimer> timer;

    /**
     * @brief 准备 VDD 驱动和显示器，不修改 Windows 显示拓扑。
     * @param config 已解析的会话配置；成功时写回 VDD 设备 ID。
     * @param session 用于标识和配置显示器的启动会话。
     * @param pre_vdd_devices 接收新建显示器前捕获的物理显示器快照；
     *        有值但为空表示主机确实无头。
     * @param monitor_created 接收本次准备是否新建或重建了 VDD monitor，
     *        包括等待设备失败后的恢复重建。
     */
    vdd_stage_result_e
    prepare_vdd(parsed_config_t &config,
      const rtsp_stream::launch_session_t &session,
      boost::optional<device_info_map_t> &pre_vdd_devices,
      bool &monitor_created);

    vdd_mode_update_e
    update_vdd_resolution(const parsed_config_t &config,
      const vdd_utils::VddSettings &vdd_settings,
      const std::string &vdd_device_id);

    /**
     * @brief Clear VDD session state.
     * @note This method does NOT acquire the mutex! It is intended to be used from places
     *       where the mutex has already been locked.
     */
    void
    clear_vdd_state();

    /**
     * @brief 取消旧的延迟配置或恢复任务，并清除对应的待处理状态。
     * @note 调用方必须已经持有 mutex。
     */
    void
    cancel_pending_display_retry();

    /**
     * @brief Stop timer and clear VDD state
     * @note This method does NOT acquire the mutex! It is intended to be used from places
     *       where the mutex has already been locked.
     */
    void
    stop_timer_and_clear_vdd_state();
  };

}  // namespace display_device
