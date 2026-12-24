// standard includes
#include <algorithm>
#include <chrono>
#include <fstream>
#include <thread>

// local includes
#include "color_profile.h"
#include "settings_hdr.h"
#include "settings_restore.h"
#include "src/audio.h"
#include "src/config.h"
#include "src/display_device/color_profile.h"
#include "src/display_device/session.h"
#include "src/display_device/to_string.h"
#include "src/globals.h"
#include "src/hdr/session_target.h"
#include "src/logging.h"
#include "src/rtsp.h"
#include "windows_utils.h"

namespace display_device {

  struct settings_t::persistent_data_t: display_restore_state_t {
    std::optional<win_color_profile::state_t> color_profile; /**< Temporary physical-display ICC override and its restore snapshot. */

    /**
     * @brief Check if the persistent data contains any meaningful modifications that need to be reverted.
     * @returns True if the data contains something that needs to be reverted, false otherwise.
     *
     * EXAMPLES:
     * ```cpp
     * settings_t::persistent_data_t data;
     * if (data.contains_modifications()) {
     *   // save persistent data
     * }
     * ```
     */
    [[nodiscard]] bool
    contains_modifications() const {
      return !is_topology_the_same(topology.initial, topology.modified) ||
             !privacy_primary.empty() ||
             !original_primary_display.empty() ||
             !original_modes.empty() ||
             !original_hdr_states.empty() ||
             color_profile.has_value();
    }

    friend void
    to_json(nlohmann::json &json, const persistent_data_t &data) {
      json = {
        { "topology", data.topology },
        { "original_primary_display", data.original_primary_display },
        { "original_modes", data.original_modes },
        { "original_hdr_states", data.original_hdr_states },
      };
      if (data.color_profile) {
        json["color_profile"] = *data.color_profile;
      }
      if (!data.privacy_primary.empty()) json["privacy_primary"] = data.privacy_primary;
    }

    friend void
    from_json(const nlohmann::json &json, persistent_data_t &data) {
      json.at("topology").get_to(data.topology);
      json.at("original_primary_display").get_to(data.original_primary_display);
      json.at("original_modes").get_to(data.original_modes);
      json.at("original_hdr_states").get_to(data.original_hdr_states);
      data.privacy_primary = json.value("privacy_primary", std::string {});
      if (const auto profile = json.find("color_profile"); profile != json.end() && !profile->is_null()) {
        data.color_profile = profile->get<win_color_profile::state_t>();
      }
      else {
        data.color_profile.reset();
      }
    }
  };

  struct settings_t::audio_data_t {
    /**
     * @brief A reference to the audio context that will automatically extend the audio session.
     * @note It is auto-initialized here for convenience.
     */
    decltype(audio::get_audio_ctx_ref()) audio_ctx_ref { audio::get_audio_ctx_ref() };
  };

  namespace {

    /**
     * @brief Get one of the primary display ids found in the topology metadata.
     * @param metadata Topology metadata that also includes current active topology.
     * @return Device id for the primary device, or empty string if primary device not found somehow.
     *
     * EXAMPLES:
     * ```cpp
     * topology_metadata_t metadata;
     * const std::string primary_device_id = get_current_primary_display(metadata);
     * ```
     */
    std::string
    get_current_primary_display(const topology_metadata_t &metadata) {
      for (const auto &group : metadata.current_topology) {
        for (const auto &device_id : group) {
          if (is_primary_device(device_id)) {
            return device_id;
          }
        }
      }

      return std::string {};
    }

    /**
     * @brief Compute the new primary display id based on the information we have.
     * @param original_primary_display Original device id (the one before our first modification or from current topology).
     * @param metadata The current metadata that we are evaluating.
     * @return Primary display id that matches the requirements.
     *
     * EXAMPLES:
     * ```cpp
     * topology_metadata_t metadata;
     * const std::string primary_device_id = determine_new_primary_display("MY_DEVICE_ID", metadata);
     * ```
     */
    std::string
    determine_new_primary_display(const std::string &original_primary_display, const topology_metadata_t &metadata) {
      if (metadata.primary_device_requested) {
        // Primary device was requested - no device was specified by user.
        // This means we are keeping whatever display we have.
        return original_primary_display;
      }

      // For primary devices it is enough to set 1 as a primary display, as the whole duplicated group
      // will become primary displays.
      const auto new_primary_device { metadata.duplicated_devices.front() };
      return new_primary_device;
    }

    bool
    is_physical_primary_candidate(const std::string &device_id, const std::string &vdd_device_id) {
      return !device_id.empty() &&
             device_id != vdd_device_id &&
             get_display_friendly_name(device_id) != ZAKO_NAME;
    }

    std::string
    find_physical_primary_candidate(const active_topology_t &topology, const std::string &vdd_device_id) {
      for (const auto &group : topology) {
        for (const auto &device_id : group) {
          if (is_physical_primary_candidate(device_id, vdd_device_id)) {
            return device_id;
          }
        }
      }

      return std::string {};
    }

    bool
    should_restore_physical_primary_for_vdd_secondary(const parsed_config_t &config) {
      return config.use_vdd &&
             *config.use_vdd &&
             config.vdd_prep == parsed_config_t::vdd_prep_e::vdd_as_secondary;
    }

    /**
     * @brief Change the primary display based on the configuration and previously configured primary display.
     *
     * The function performs the necessary steps for changing the primary display if needed.
     * It also evaluates for possible changes in the configuration and undoes the changes
     * we have made before.
     *
     * @param config Parsed display configuration.
     * @param previous_primary_display Device id of the original primary display we have initially changed (can be empty).
     * @param metadata Additional data with info about the current topology.
     * @return Device id to be used when reverting all settings (can be empty string), or an empty optional if the function fails.
     */
    boost::optional<std::string>
    handle_primary_display_configuration(const parsed_config_t &config, std::string previous_primary_display, const topology_metadata_t &metadata) {
      const bool saved_primary_inactive = !previous_primary_display.empty() &&
                                          !get_device_ids_from_topology(metadata.current_topology).contains(previous_primary_display);
      if (saved_primary_inactive) {
        const auto devices = enum_available_devices_checked();
        if (devices && !devices->contains(previous_primary_display)) {
          BOOST_LOG(info) << "Discarding saved primary display that is no longer connected: " << previous_primary_display;
          previous_primary_display.clear();
        }
      }

      if (config.device_prep == parsed_config_t::device_prep_e::ensure_primary) {
        if (metadata.primary_device_requested && saved_primary_inactive) {
          return previous_primary_display;
        }
        const auto original_primary_display { previous_primary_display.empty() ? get_current_primary_display(metadata) : previous_primary_display };
        const auto new_primary_display { determine_new_primary_display(original_primary_display, metadata) };

        BOOST_LOG(info) << "Changing primary display to: " << new_primary_display;
        if (!set_as_primary_device(new_primary_display)) {
          // Error already logged
          return boost::none;
        }

        // Here we preserve the data from persistence (unless there's none) as in the end that is what we want to go back to.
        return original_primary_display;
      }

      if (should_restore_physical_primary_for_vdd_secondary(config)) {
        // A headless host has no physical primary to restore. After VDD prep,
        // the VDD-only topology is already valid and the VDD is necessarily
        // Windows' primary display.
        if (is_vdd_only_topology(metadata.current_topology, config.device_id)) {
          BOOST_LOG(info) << "VDD-only topology detected; keeping VDD as the active primary display";
          return previous_primary_display;
        }

        auto physical_primary_display = previous_primary_display;
        if (saved_primary_inactive || !is_physical_primary_candidate(physical_primary_display, config.device_id)) {
          physical_primary_display = get_current_primary_display(metadata);
          if (!is_physical_primary_candidate(physical_primary_display, config.device_id)) {
            physical_primary_display = find_physical_primary_candidate(metadata.current_topology, config.device_id);
          }
        }

        if (physical_primary_display.empty()) {
          BOOST_LOG(error) << "Failed to find a physical display to use as primary for VDD secondary mode.";
          return boost::none;
        }

        BOOST_LOG(info) << "Changing primary display to physical display for VDD secondary mode: " << physical_primary_display;
        if (!set_as_primary_device(physical_primary_display)) {
          // Error already logged
          return boost::none;
        }

        return saved_primary_inactive ? previous_primary_display : std::string {};
      }

      // An inactive saved primary can only be dealt with during restoration.
      if (saved_primary_inactive) {
        return previous_primary_display;
      }
      if (!previous_primary_display.empty()) {
        BOOST_LOG(info) << "Changing primary display back to: " << previous_primary_display;
        if (!set_as_primary_device(previous_primary_display)) {
          const auto devices = enum_available_devices_checked();
          if (devices && !devices->contains(previous_primary_display)) {
            BOOST_LOG(info) << "Saved primary display disconnected during configuration; keeping the current primary";
            return std::string {};
          }
          return boost::none;
        }
      }

      return std::string {};
    }

    /**
     * @brief Compute the new display modes based on the information we have.
     * @param resolution Resolution value from the configuration.
     * @param refresh_rate Refresh rate value from the configuration.
     * @param original_display_modes Original display modes (the ones before our first modification or from current topology)
     *                               that we use as a base we will apply changes to.
     * @param metadata The current metadata that we are evaluating.
     * @return New display modes for the topology.
     */
    device_display_mode_map_t
    determine_new_display_modes(const boost::optional<resolution_t> &resolution, const boost::optional<refresh_rate_t> &refresh_rate, const device_display_mode_map_t &original_display_modes, const topology_metadata_t &metadata) {
      device_display_mode_map_t new_modes { original_display_modes };

      if (resolution) {
        // For duplicate devices the resolution must match no matter what, otherwise
        // they cannot be duplicated, which breaks Windows' rules.
        for (const auto &device_id : metadata.duplicated_devices) {
          new_modes[device_id].resolution = *resolution;
        }
      }

      if (refresh_rate) {
        if (metadata.primary_device_requested) {
          // No device has been specified, so if they're all are primary devices
          // we need to apply the refresh rate change to all duplicates
          for (const auto &device_id : metadata.duplicated_devices) {
            new_modes[device_id].refresh_rate = *refresh_rate;
          }
        }
        else {
          // Even if we have duplicate devices, their refresh rate may differ
          // and since the device was specified, let's apply the refresh
          // rate only to the specified device.
          new_modes[metadata.duplicated_devices.front()].refresh_rate = *refresh_rate;
        }
      }

      return new_modes;
    }

    /**
     * @brief Remove entries from a device_id-keyed map whose keys are not in the valid set.
     */
    template <typename MapT>
    void
    filter_stale_devices(MapT &map, const std::unordered_set<std::string> &valid_ids, const char *label) {
      for (auto it = map.begin(); it != map.end();) {
        if (valid_ids.find(it->first) == valid_ids.end()) {
          BOOST_LOG(warning) << "Removing stale device from " << label << ": " << it->first;
          it = map.erase(it);
        }
        else {
          ++it;
        }
      }
    }

    constexpr auto is_vdd_entry = [](const auto &entry) {
      return get_display_friendly_name(entry.first) == ZAKO_NAME;
    };

    /**
     * @brief Modify the display modes based on the configuration and previously configured display modes.
     *
     * The function performs the necessary steps for changing the display modes if needed.
     * It also evaluates for possible changes in the configuration and undoes the changes
     * we have made before.
     *
     * @param resolution Resolution value from the configuration.
     * @param refresh_rate Refresh rate value from the configuration.
     * @param previous_display_modes Original display modes that we have initially changed (can be empty).
     * @param metadata Additional data with info about the current topology.
     * @return Display modes to be used when reverting all settings (can be empty map), or an empty optional if the function fails.
     */
    boost::optional<device_display_mode_map_t>
    handle_display_mode_configuration(const boost::optional<resolution_t> &resolution, const boost::optional<refresh_rate_t> &refresh_rate, const device_display_mode_map_t &previous_display_modes, const topology_metadata_t &metadata) {
      // Build a set of device IDs present in current topology to filter out stale entries
      // (e.g. old VDD device IDs lingering in persistent_data after a client switch).
      const auto valid_device_ids { get_device_ids_from_topology(metadata.current_topology) };
      const std::unordered_set<std::string> valid_ids_set(valid_device_ids.begin(), valid_device_ids.end());

      if (resolution || refresh_rate) {
        auto original_display_modes = previous_display_modes;
        if (!complete_mode_baseline(original_display_modes, valid_device_ids)) return boost::none;
        auto new_display_modes { determine_new_display_modes(resolution, refresh_rate, original_display_modes, metadata) };

        filter_stale_devices(new_display_modes, valid_ids_set, "display modes");

        BOOST_LOG(info) << "Changing display modes to: " << to_string(new_display_modes);
        if (!set_display_modes(new_display_modes)) {
          // Error already logged
          return boost::none;
        }

        // Here we preserve the data from persistence (unless there's none) as in the end that is what we want to go back to.
        return original_display_modes;
      }

      if (!previous_display_modes.empty()) {
        device_display_mode_map_t filtered_modes { previous_display_modes };
        filter_stale_devices(filtered_modes, valid_ids_set, "rollback display modes");

        if (!filtered_modes.empty()) {
          BOOST_LOG(info) << "Changing display modes back to: " << to_string(filtered_modes);
          if (!set_display_modes(filtered_modes)) {
            // Error already logged
            return boost::none;
          }
        }
      }

      return device_display_mode_map_t {};
    }

    /**
     * @brief Reverse ("blank") HDR states for newly enabled devices.
     *
     * Some newly enabled displays do not handle HDR state correctly (IDD HDR display for example).
     * The colors can become very blown out/high contrast. A simple workaround is to toggle the HDR state
     * once the display has "settled down" or something.
     *
     * This is what this function does, it changes the HDR state to the opposite states that we will have in the
     * end, sleeps for a little and then allows us to continue changing HDR states to the final ones.
     *
     * "blank" comes as an inspiration from "vblank" as this function is meant to be used before changing the HDR
     * states to clean up something.
     *
     * @param states Final states for the devices that we want to blank.
     * @param newly_enabled_devices Devices to perform blanking for.
     * @return False if the function has failed to set HDR states, true otherwise.
     *
     * EXAMPLES:
     * ```cpp
     * hdr_state_map_t new_states;
     * const bool success = blank_hdr_states(new_states, { "DEVICE_ID" });
     * ```
     */
    bool
    blank_hdr_states(const hdr_state_map_t &states, const std::unordered_set<std::string> &newly_enabled_devices) {
      const std::chrono::milliseconds delay { 2333 };
      if (delay > std::chrono::milliseconds::zero()) {
        bool state_changed { false };
        auto toggled_states { states };
        for (const auto &device_id : newly_enabled_devices) {
          auto state_it { toggled_states.find(device_id) };
          if (state_it == std::end(toggled_states)) {
            continue;
          }

          if (state_it->second == hdr_state_e::enabled) {
            state_it->second = hdr_state_e::disabled;
            state_changed = true;
          }
          else if (state_it->second == hdr_state_e::disabled) {
            state_it->second = hdr_state_e::enabled;
            state_changed = true;
          }
        }

        if (state_changed) {
          BOOST_LOG(debug) << "Toggling HDR states for newly enabled devices and waiting for " << delay.count() << "ms before actually applying the correct states.";
          if (!set_hdr_states(toggled_states)) {
            // Error already logged
            return false;
          }

          std::this_thread::sleep_for(delay);
        }
      }

      return true;
    }

    /**
     * @brief Wait for display operations to stabilize before HDR changes.
     *
     * This function ensures that other display operations (topology changes,
     * mode changes, primary display changes) have stabilized before applying
     * HDR state changes. This prevents conflicts and ensures proper HDR handling.
     *
     * @param metadata Topology metadata containing information about current state.
     * @return True if operations have stabilized, false if timeout occurred.
     *
     * EXAMPLES:
     * ```cpp
     * topology_metadata_t metadata;
     * if (wait_for_display_stability(metadata)) {
     *   // Safe to apply HDR changes
     * }
     * ```
     */
    bool
    wait_for_display_stability(const topology_metadata_t &metadata) {
      constexpr int max_attempts = 10;
      constexpr auto stability_check_interval = std::chrono::milliseconds(500);
      constexpr auto max_wait_time = std::chrono::milliseconds(5000);

      BOOST_LOG(debug) << "等待显示器操作稳定，准备进行HDR切换...";

      auto start_time = std::chrono::steady_clock::now();

      for (int attempt = 0; attempt < max_attempts; ++attempt) {
        // 检查是否超时
        auto elapsed = std::chrono::steady_clock::now() - start_time;
        if (elapsed > max_wait_time) {
          BOOST_LOG(warning) << "等待显示器稳定超时，继续执行HDR切换";
          return false;
        }

        // 检查当前拓扑是否稳定
        auto current_topology = get_current_topology();
        if (is_topology_the_same(current_topology, metadata.current_topology)) {
          // 检查显示模式是否稳定
          auto current_modes = get_current_display_modes(get_device_ids_from_topology(current_topology));
          bool modes_stable = true;

          for (const auto &device_id : metadata.duplicated_devices) {
            auto current_mode_it = current_modes.find(device_id);
            if (current_mode_it == current_modes.end()) {
              modes_stable = false;
              break;
            }
          }

          if (modes_stable) {
            BOOST_LOG(debug) << "显示器操作已稳定，可以进行HDR切换";
            return true;
          }
        }

        std::this_thread::sleep_for(stability_check_interval);
      }

      BOOST_LOG(warning) << "显示器稳定检查达到最大尝试次数，继续执行HDR切换";
      return false;
    }

    /**
     * @brief Modify the display HDR states based on the configuration and previously configured display HDR states.
     *
     * The function performs the necessary steps for changing the display HDR states if needed.
     * It also evaluates for possible changes in the configuration and undoes the changes
     * we have made before.
     *
     * @param change_hdr_state HDR state value from the configuration.
     * @param previous_hdr_states Original display HDR states have initially changed (can be empty).
     * @param metadata Additional data with info about the current topology.
     * @return Display HDR states to be used when reverting all settings (can be empty map), or an empty optional if the function fails.
     */
    boost::optional<hdr_state_map_t>
    handle_hdr_state_configuration(const boost::optional<bool> &change_hdr_state, const hdr_state_map_t &previous_hdr_states, const topology_metadata_t &metadata, const std::string &force_commit_device_id) {
      // Build valid device ID set from current topology to filter stale entries
      const auto valid_device_ids { get_device_ids_from_topology(metadata.current_topology) };
      const std::unordered_set<std::string> valid_ids_set(valid_device_ids.begin(), valid_device_ids.end());

      if (change_hdr_state) {
        const auto current_hdr_states { get_current_hdr_states(valid_device_ids) };
        if (current_hdr_states.empty()) {
          return boost::none;
        }

        auto original_hdr_states { previous_hdr_states };
        for (const auto &[device_id, state] : current_hdr_states) {
          original_hdr_states.try_emplace(device_id, state);
        }

        auto new_hdr_states { determine_new_hdr_states(change_hdr_state, original_hdr_states, metadata) };
        filter_stale_devices(new_hdr_states, valid_ids_set, "HDR states");

        // 已处于目标状态的显示器不再重复提交，避免 HDR 会话恢复时出现屏幕切换。
        // 例外一：本次新启用的显示器仍走原有的 blank 规避，防止 IDD 偏色。
        // 例外二：force_commit_device_id（刚创建/重建的 VDD）状态读取可能滞后，
        // 跳过会导致主机端实际仍为 SDR。
        for (auto it = new_hdr_states.begin(); it != new_hdr_states.end();) {
          const auto current_it { current_hdr_states.find(it->first) };
          const bool newly_enabled { metadata.newly_enabled_devices.contains(it->first) };
          const bool needs_commit { newly_enabled || current_it == std::end(current_hdr_states) ||
                                    current_it->second != it->second || it->first == force_commit_device_id };
          if (!needs_commit) {
            BOOST_LOG(debug) << "HDR state for " << it->first << " is already " << to_string(it->second) << ", skipping";
            it = new_hdr_states.erase(it);
          }
          else {
            ++it;
          }
        }

        if (new_hdr_states.empty()) {
          BOOST_LOG(info) << "All HDR states already match the target; skipping the HDR commit";
          return original_hdr_states;
        }

        BOOST_LOG(info) << "Changing hdr states to: " << to_string(new_hdr_states);
        if (!blank_hdr_states(new_hdr_states, metadata.newly_enabled_devices) || !set_hdr_states(new_hdr_states, force_commit_device_id)) {
          // Error already logged
          return boost::none;
        }

        // Here we preserve the data from persistence (unless there's none) as in the end that is what we want to go back to.
        return original_hdr_states;
      }

      if (!previous_hdr_states.empty()) {
        hdr_state_map_t filtered_hdr { previous_hdr_states };
        filter_stale_devices(filtered_hdr, valid_ids_set, "rollback HDR states");

        if (!filtered_hdr.empty()) {
          BOOST_LOG(info) << "Changing hdr states back to: " << to_string(filtered_hdr);
          if (!blank_hdr_states(filtered_hdr, metadata.newly_enabled_devices) || !set_hdr_states(filtered_hdr)) {
            // Error already logged
            return boost::none;
          }
        }
      }

      return hdr_state_map_t {};
    }

    /**
     * @brief Revert settings to the ones found in the persistent data.
     * @param data Reference to persistent data containing original settings.
     * @param data_modified Reference to a boolean that is set to true if changes are made to the persistent data reference.
     * @return True if all settings within persistent data have been reverted, false otherwise.
     *
     * EXAMPLES:
     * ```cpp
     * bool data_modified { false };
     * settings_t::persistent_data_t data;
     *
     * if (!try_revert_settings(data, data_modified)) {
     *   if (data_modified) {
     *     // Update the persistent file
     *   }
     * }
     * ```
     */
    bool
    try_revert_settings(settings_t::persistent_data_t &data, bool &data_modified, bool skip_vdd_destroy = false) {
      try {
        nlohmann::json json_data = data;
        BOOST_LOG(debug) << "Reverting persistent display settings from:\n"
                         << json_data.dump(4);
      }
      catch (const std::exception &err) {
        BOOST_LOG(error) << "Failed to dump persistent display settings: " << err.what();
      }

      if (!data.contains_modifications()) {
        return true;
      }

      bool partially_failed = false;
      if (data.color_profile) {
        if (data.color_profile->version != win_color_profile::state_t::current_version) {
          BOOST_LOG(warning) << "Discarding an incompatible persisted color-profile snapshot";
          data.color_profile.reset();
          data_modified = true;
        }
        else if (win_color_profile::restore(*data.color_profile)) {
          data.color_profile.reset();
          data_modified = true;
        }
        else {
          // Keep the snapshot for a later retry, but do not let one missing
          // display prevent HDR, mode, primary-display, or topology recovery.
          partially_failed = true;
        }
      }

      // Keep the original snapshot intact so a partial restore can be retried.
      auto restore_topology = data.topology;

      // 在移除VDD之前，先检查拓扑中是否有VDD
      // 收集VDD的设备ID，分别记录：
      // - vdd_device_ids: 所有VDD设备ID（用于从HDR/modes中清理）
      // - vdd_in_modified_only: 只在modified拓扑中的VDD（需要销毁）
      std::unordered_set<std::string> vdd_device_ids;
      std::unordered_set<std::string> vdd_in_initial;

      // 收集 initial 拓扑中的 VDD
      for (const auto &group : data.topology.initial) {
        for (const auto &device_id : group) {
          const auto friendly_name = get_display_friendly_name(device_id);
          if (friendly_name == ZAKO_NAME) {
            vdd_device_ids.insert(device_id);
            vdd_in_initial.insert(device_id);
          }
        }
      }

      // 收集 modified 拓扑中的 VDD
      for (const auto &group : data.topology.modified) {
        for (const auto &device_id : group) {
          const auto friendly_name = get_display_friendly_name(device_id);
          if (friendly_name == ZAKO_NAME) {
            vdd_device_ids.insert(device_id);
          }
        }
      }

      // 如果有VDD不在initial拓扑中（由Sunshine创建），则销毁
      // 如果VDD在initial拓扑中（用户常驻VDD），则保留
      // 如果启用了"保持启用"模式，也保留VDD
      bool should_destroy_vdd = false;
      if (!config::video.vdd_keep_enabled) {
        for (const auto &vdd_id : vdd_device_ids) {
          if (vdd_in_initial.count(vdd_id) == 0) {
            should_destroy_vdd = true;
            break;
          }
        }
      }

      if (skip_vdd_destroy) {
        BOOST_LOG(debug) << "VDD已由调用方销毁，跳过try_revert_settings中的VDD销毁逻辑";
      }
      else if (config::video.vdd_keep_enabled) {
        BOOST_LOG(debug) << "VDD保持启用模式已开启，保留VDD";
      }
      else if (should_destroy_vdd) {
        BOOST_LOG(info) << "检测到Sunshine创建的VDD（不在初始拓扑中），销毁VDD";
        display_device::session_t::get().destroy_vdd_monitor();
      }
      else if (!vdd_in_initial.empty()) {
        BOOST_LOG(debug) << "VDD在初始拓扑中（常驻VDD），保留不销毁";
      }

      // Reuse one checked enumeration for both layouts. A failed query cannot
      // tell us which outputs have been disconnected.
      const auto devices = enum_available_devices_checked();
      if (!devices) {
        return false;
      }
      // With no topology switch, keep_live_settings validates the entire clone group.
      const bool keep_vdd = config::video.vdd_keep_enabled &&
                            (!data.privacy_primary.empty() || is_topology_the_same(data.topology.initial, data.topology.modified));
      auto removed_ids = remove_vdd_from_topology(restore_topology.initial, *devices, keep_vdd);
      const auto removed_from_modified = remove_vdd_from_topology(restore_topology.modified, *devices, keep_vdd);
      removed_ids.insert(removed_from_modified.begin(), removed_from_modified.end());

      if (!removed_ids.empty()) {
        BOOST_LOG(info) << "Excluded unavailable or temporary displays from the restore topology";

        // Skip per-display settings for paths excluded from restoration.
        for (const auto &id : removed_ids) {
          const bool removed_hdr = data.original_hdr_states.erase(id) > 0;
          const bool removed_mode = data.original_modes.erase(id) > 0;
          if (removed_hdr || removed_mode) {
            data_modified = true;
          }
        }
      }

      auto result = restore_display_settings(data, restore_topology, data_modified);
      // Fix HDR states for newly enabled devices
      if (!result.newly_enabled_devices.empty()) {
        const auto current_hdr_states = get_current_hdr_states(get_device_ids_from_topology(result.active_topology));
        BOOST_LOG(debug) << "Trying to fix HDR states (if needed).";
        blank_hdr_states(current_hdr_states, result.newly_enabled_devices);
        set_hdr_states(current_hdr_states);
      }

      return result.success && !partially_failed;
    }

    /**
     * @brief Save settings to the JSON file.
     * @param filepath Filepath for the persistent data.
     * @param data Persistent data to save.
     * @return True if the filepath is empty or the data was saved to the file, false otherwise.
     *
     * EXAMPLES:
     * ```cpp
     * settings_t::persistent_data_t data;
     *
     * if (save_settings("/foo/bar.json", data)) {
     *   // Do stuff...
     * }
     * ```
     */
    bool
    save_settings(const std::filesystem::path &filepath, const settings_t::persistent_data_t &data) {
      if (filepath.empty()) {
        BOOST_LOG(warning) << "No filename was specified for persistent display device configuration.";
        return true;
      }

      try {
        // Keep the last complete restore snapshot across interrupted writes.
        auto temporary = filepath;
        temporary += L".tmp";
        auto cleanup = util::fail_guard([&]() {
          std::error_code ignored;
          std::filesystem::remove(temporary, ignored);
        });
        std::ofstream file(temporary, std::ios::out | std::ios::trunc);
        if (!file.is_open()) {
          BOOST_LOG(error) << "Failed to open persistent display settings for writing: " << filepath;
          return false;
        }
        nlohmann::json json_data = data;

        // Write json with indentation
        file << std::setw(4) << json_data << std::endl;
        file.close();
        if (!file || !MoveFileExW(temporary.c_str(), filepath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
          BOOST_LOG(error) << "Failed to write persistent display settings: " << filepath;
          return false;
        }
        cleanup.disable();
        BOOST_LOG(debug) << "Saved persistent display settings:\n"
                         << json_data.dump(4);
        return true;
      }
      catch (const std::exception &err) {
        BOOST_LOG(error) << "Failed to save display settings: " << err.what();
      }

      return false;
    }

    /**
     * @brief Load persistent data from the JSON file.
     * @param filepath Filepath to load data from.
     * @return Unique pointer to the persistent data if it was loaded successfully, nullptr otherwise.
     *
     * EXAMPLES:
     * ```cpp
     * auto data = load_settings("/foo/bar.json");
     * ```
     */
    std::unique_ptr<settings_t::persistent_data_t>
    load_settings(const std::filesystem::path &filepath) {
      try {
        if (!filepath.empty() && std::filesystem::exists(filepath)) {
          std::ifstream file(filepath);
          return std::make_unique<settings_t::persistent_data_t>(nlohmann::json::parse(file));
        }
      }
      catch (const std::exception &err) {
        BOOST_LOG(error) << "Failed to load saved display settings: " << err.what();
      }

      return nullptr;
    }

    /**
     * @brief Remove the file.
     * @param filepath Filepath to remove.
     *
     * EXAMPLES:
     * ```cpp
     * remove_file("/foo/bar.json");
     * ```
     */
    void
    remove_file(const std::filesystem::path &filepath) {
      try {
        if (!filepath.empty()) {
          std::filesystem::remove(filepath);
        }
      }
      catch (const std::exception &err) {
        BOOST_LOG(error) << "Failed to remove " << filepath << ". Error: " << err.what();
      }
    }

  }  // namespace

  settings_t::settings_t() = default;

  settings_t::~settings_t() = default;

  bool
  settings_t::save_privacy_baseline() {
    if (filepath.empty()) return false;
    const auto topology = get_current_topology();
    if (!persistent_data) persistent_data = load_settings(filepath);
    if (topology.empty()) {
      // A cold headless console has no original screen to save. An inaccessible CCD
      // query or a nonempty set of paths we could not identify is a different result.
      const auto active = w_utils::query_display_config(w_utils::ACTIVE_ONLY_DEVICES);
      return active && active->paths.empty();
    }
    const auto devices = enum_available_devices_checked();
    if (!devices) return false;
    const auto primary = std::ranges::find_if(*devices, [](const auto &entry) {
      return entry.second.device_state == device_state_e::primary;
    });
    if (primary == devices->end()) return false;

    persistent_data_t snapshot = persistent_data ? *persistent_data : persistent_data_t {};
    if (snapshot.topology.initial.empty()) snapshot.topology.initial = topology;
    snapshot.topology.modified = topology;
    if (snapshot.privacy_primary.empty()) {
      const auto initial_ids = get_device_ids_from_topology(snapshot.topology.initial);
      const bool saved_primary_available = initial_ids.contains(snapshot.original_primary_display) && devices->contains(snapshot.original_primary_display);
      snapshot.privacy_primary = saved_primary_available ? snapshot.original_primary_display : primary->first;
    }
    // In exclusive mode this physical device becomes inactive. Replaying it as
    // a working-layout primary during apply_config would make the launch fail.
    snapshot.original_primary_display.clear();
    if (!save_settings(filepath, snapshot)) return false;
    persistent_data = std::make_unique<persistent_data_t>(std::move(snapshot));
    return true;
  }

  bool
  settings_t::load_privacy_baseline() {
    if (persistent_data) return !persistent_data->privacy_primary.empty();
    auto saved = load_settings(filepath);
    if (!saved || saved->privacy_primary.empty()) return false;
    persistent_data = std::move(saved);
    return true;
  }

  void
  settings_t::capture_audio_sink() {
    if (audio_data) {
      return;
    }

    BOOST_LOG(debug) << "Capturing audio sink before changing display";
    audio_data = std::make_unique<audio_data_t>();

    // The display change may disable the endpoint of the default playback device, and Windows moves
    // the default away before the audio sink switch could record it: hand the roles captured now,
    // while every device is still present, to the audio control as the originals.
    if (audio_data->audio_ctx_ref && audio_data->audio_ctx_ref->control) {
      audio_data->audio_ctx_ref->control->capture_original_defaults();
    }
  }

  void
  settings_t::release_audio_sink() {
    if (!audio_data) {
      return;
    }

    BOOST_LOG(debug) << "Releasing captured audio sink";
    audio_data = nullptr;
  }

  bool
  settings_t::is_changing_settings_going_to_fail() const {
    const bool session_locked = w_utils::is_user_session_locked();

    // 如果会话已锁定，直接返回true，跳过CCD API测试
    // 这避免了在锁屏状态下频繁调用显示API导致ERROR_ACCESS_DENIED和WATCHDOG事件
    if (session_locked) {
      BOOST_LOG(info) << "Changing settings will fail - session_locked: true";
      return true;
    }

    const bool no_ccd_access = w_utils::test_no_access_to_ccd_api();
    if (no_ccd_access) {
      BOOST_LOG(info) << "Changing settings will fail - no_ccd_access: true";
    }

    return no_ccd_access;
  }

  namespace {
    struct active_display_t {
      topology_pair_t topology;
      topology_metadata_t metadata;
      bool mode_requested { false };
      device_display_mode_map_t original_modes;
      device_display_mode_map_t requested_modes;
      bool hdr_requested { false };
      hdr_state_map_t original_hdr_states;
      hdr_state_map_t target_hdr_states;
    };

    std::optional<active_display_t>
    read_active_display(const parsed_config_t &config) {
      const auto topology = get_current_topology_metadata(config.device_id);
      if (!topology || topology->metadata.duplicated_devices.empty()) return std::nullopt;

      active_display_t active {};
      active.topology = topology->pair;
      active.metadata = topology->metadata;

      if (config.resolution || config.refresh_rate) {
        active.mode_requested = true;
        // A clone group shares a source resolution. Leave all other sources alone.
        const auto &group = active.metadata.duplicated_devices;
        const std::unordered_set<std::string> ids(group.begin(), group.end());
        active.original_modes = get_current_display_modes(ids);
        if (active.original_modes.size() != ids.size()) return std::nullopt;
        active.requested_modes = determine_new_display_modes(config.resolution, config.refresh_rate, active.original_modes, active.metadata);
      }

      if (config.change_hdr_state) {
        active.hdr_requested = true;
        // Only the target clone group is read: determine_new_hdr_states()
        // never changes other displays, so an unrelated display's failed
        // HDR query must not block this group's mode/HDR request, and other
        // displays' restore baselines are saved by the full-config path.
        // Checked read: a failed query is unavailable (deferred retry),
        // while a display without HDR support is simply omitted. Treating
        // the old `unknown` as a match would drop an HDR-only request and
        // could persist `unknown` as the restore baseline.
        const auto &group = active.metadata.duplicated_devices;
        const std::unordered_set<std::string> group_ids(group.begin(), group.end());
        const auto hdr_states = w_utils::get_current_hdr_states_checked(group_ids);
        if (!hdr_states) return std::nullopt;
        active.original_hdr_states = *hdr_states;
        active.target_hdr_states = determine_new_hdr_states(config.change_hdr_state, active.original_hdr_states, active.metadata);
      }

      return active;
    }

    bool
    active_display_mode_needed(const active_display_t &active) {
      return active.mode_requested && !display_modes_match(active.original_modes, active.requested_modes);
    }

    bool
    active_display_hdr_needed(const active_display_t &active) {
      return active.hdr_requested && active.original_hdr_states != active.target_hdr_states;
    }
  }  // namespace

  std::optional<bool>
  settings_t::active_mode_change_needed(const parsed_config_t &config, bool force_commit_vdd_hdr) const {
    if (!config.resolution && !config.refresh_rate && !config.change_hdr_state) return false;
    const auto active = read_active_display(config);
    if (!active) return std::nullopt;
    if (active_display_mode_needed(*active)) return true;
    // A fresh VDD without HDR support has nothing to force-commit.
    if (force_commit_vdd_hdr && config.change_hdr_state && active->original_hdr_states.contains(config.device_id)) return true;
    return active_display_hdr_needed(*active);
  }

  std::optional<bool>
  settings_t::apply_active_display_mode(const parsed_config_t &config, bool force_commit_vdd_hdr) {
    // Re-read after capture drains, since Windows may have changed the mode.
    const auto active = read_active_display(config);
    if (!active) return std::nullopt;

    const std::string force_commit_device_id { force_commit_vdd_hdr ? config.device_id : std::string {} };
    const bool mode_needed = active_display_mode_needed(*active);
    const bool hdr_needed = active_display_hdr_needed(*active) ||
                            (force_commit_vdd_hdr && active->hdr_requested && active->original_hdr_states.contains(config.device_id));
    if (!mode_needed && !hdr_needed) return true;

    const auto ensure_persistent_data = [this, &active]() {
      if (!persistent_data) {
        persistent_data = std::make_unique<persistent_data_t>();
        persistent_data->topology = active->topology;
      }
    };

    bool data_changed { false };
    if (mode_needed) {
      // Preserve the first physical mode across retries and subsequent reconfigurations.
      auto original_modes { active->original_modes };
      filter_persisted_modes(original_modes, active->topology.modified, config::video.vdd_keep_enabled, is_vdd_entry);
      if (!original_modes.empty()) {
        ensure_persistent_data();
        persistent_data->original_modes.insert(original_modes.begin(), original_modes.end());
        data_changed = true;
      }
    }

    if (active->hdr_requested) {
      // Preserve the first HDR state across retries and subsequent reconfigurations.
      // Never persist `unknown`: it cannot be restored on disconnect, and
      // keeping it would block a later readable state from becoming the baseline.
      auto original_hdr_states { persistent_data ? persistent_data->original_hdr_states : hdr_state_map_t {} };
      std::erase_if(original_hdr_states, [](const auto &entry) {
        return entry.second == hdr_state_e::unknown;
      });
      for (const auto &[device_id, state] : active->original_hdr_states) {
        if (state != hdr_state_e::unknown) {
          original_hdr_states.try_emplace(device_id, state);
        }
      }
      std::erase_if(original_hdr_states, is_vdd_entry);
      if (!original_hdr_states.empty() ||
          (persistent_data && persistent_data->original_hdr_states != original_hdr_states)) {
        ensure_persistent_data();
        persistent_data->original_hdr_states = std::move(original_hdr_states);
        data_changed = true;
      }
    }

    if (data_changed && !save_settings(filepath, *persistent_data)) {
      return std::nullopt;
    }

    if (mode_needed) {
      BOOST_LOG(info) << "[Display Deferred Retry] Applying active display modes: " << to_string(active->requested_modes);
      if (!set_display_modes(active->requested_modes)) {
        return false;
      }
    }

    if (active->hdr_requested) {
      if (mode_needed) {
        BOOST_LOG(info) << "检测到HDR切换操作，等待其他显示器操作稳定...";
        if (!wait_for_display_stability(active->metadata)) {
          BOOST_LOG(warning) << "显示器稳定检查未完全通过，但继续执行HDR切换";
        }
      }

      // Re-read after the mode change; Windows may report a different HDR state now.
      // Same group scope as read_active_display(): unrelated displays are
      // neither written nor baselined by this path.
      const auto &group = active->metadata.duplicated_devices;
      const std::unordered_set<std::string> group_ids(group.begin(), group.end());
      const auto checked_hdr_states = w_utils::get_current_hdr_states_checked(group_ids);
      if (!checked_hdr_states) {
        // Once the mode write above has happened, this attempt must report a
        // value so the gate bumps its generation and the encoder picks up the
        // new desktop size. Only a failure before any write may stay empty
        // and consume a deferred retry instead.
        return mode_needed ? std::optional<bool> { false } : std::nullopt;
      }
      const auto &current_hdr_states { *checked_hdr_states };
      const auto target_hdr_states { determine_new_hdr_states(config.change_hdr_state, current_hdr_states, active->metadata) };
      const auto states_to_commit { changed_hdr_states(current_hdr_states, target_hdr_states, force_commit_device_id) };
      if (!states_to_commit.empty()) {
        BOOST_LOG(info) << "[Display Deferred Retry] Applying active HDR states: " << to_string(states_to_commit);
        if (!blank_hdr_states(states_to_commit, active->metadata.newly_enabled_devices) || !set_hdr_states(states_to_commit, force_commit_device_id)) {
          return false;
        }
      }
    }

    return true;
  }

  settings_t::apply_result_t
  settings_t::apply_config(
    const parsed_config_t &config,
    const rtsp_stream::launch_session_t &session,
      const boost::optional<active_topology_t> &pre_saved_initial_topology,
      bool force_commit_vdd_hdr) {
    auto profile_setting = color_profile::resolve_client_hdr_profile(
      config::get_clients_config(), session.client_cert_uuid, session.client_name);
    if (!profile_setting) {
      BOOST_LOG(warning) << "Ignoring invalid client color-profile setting: " << profile_setting.error;
      profile_setting = {};
    }
    else if (profile_setting.used_legacy_name) {
      BOOST_LOG(warning) << "Using legacy client-name matching for an Advanced Color profile; pair the client again to bind by UUID";
    }

    const bool client_hdr_enabled = session.enable_hdr;
    // force_commit_device_id 仅在本次刚创建/重建 VDD 时为 VDD 设备 ID：
    // 此时其 HDR 状态读取可能滞后，需要无条件提交一次。
    std::string force_commit_device_id;
    if (force_commit_vdd_hdr) {
      force_commit_device_id = config.device_id;
    }

    const auto do_apply_config { [this, &pre_saved_initial_topology, &profile_setting, &session, client_hdr_enabled, &force_commit_device_id](const parsed_config_t &config) -> settings_t::apply_result_t {
      // 检测是否为VDD模式
      const bool is_vdd_mode = config.use_vdd && *config.use_vdd;

      // 根据模式选择不同的拓扑处理方式
      boost::optional<handled_topology_result_t> topology_result;
      bool failed_while_reverting_settings { false };

      if (is_vdd_mode) {
        // VDD模式：拓扑由 session_t 的 VDD 显示阶段控制，这里只获取 metadata
        // 这里不修改拓扑，分辨率、刷新率、HDR 等设置仍然会应用
        BOOST_LOG(info) << "VDD mode: topology controlled by the session VDD display stage, only getting current topology metadata";
        topology_result = get_current_topology_metadata(config.device_id);

        // 如果有预保存的初始拓扑（在 VDD 创建前保存的物理显示器拓扑），
        // 用它替换 get_current_topology_metadata 返回的初始拓扑。
        // 否则恢复时 remove_vdd_from_topology 会将初始拓扑清空，
        // 导致物理显示器无法被重新启用。
        if (topology_result && pre_saved_initial_topology && !pre_saved_initial_topology->empty()) {
          BOOST_LOG(info) << "VDD mode: using pre-saved initial topology (physical displays) instead of current VDD-only topology";
          topology_result->pair.initial = *pre_saved_initial_topology;
        }
      }
      else {
        // 普通模式：device_prep 控制拓扑
        if (config.device_prep == parsed_config_t::device_prep_e::no_operation) {
          BOOST_LOG(info) << "Display device preparation mode is set to no_operation, topology will not be changed";
        }

        const boost::optional<topology_pair_t> previously_configured_topology {
          persistent_data ? boost::make_optional(persistent_data->topology) : boost::none
        };

        // On Windows the display settings are kept per an active topology list - each topology
        // has separate configuration saved in the database. Therefore, we must always switch
        // to the topology we want to modify before we actually start applying settings.
        topology_result = handle_device_topology_configuration(config, previously_configured_topology, [&]() {
          const bool audio_sink_was_captured { audio_data != nullptr };
          if (!revert_settings(revert_reason_e::topology_switch)) {
            failed_while_reverting_settings = true;
            return false;
          }

          if (audio_sink_was_captured && !audio_data) {
            capture_audio_sink();
          }
          return true; }, pre_saved_initial_topology);
      }

      if (!topology_result) {
        // Error already logged
        return { failed_while_reverting_settings ? apply_result_t::result_e::revert_fail : apply_result_t::result_e::topology_fail };
      }

      // Once we have switched to the correct topology, we need to select where we want to
      // save persistent data.
      //
      // If we already have cached persistent data, we want to use that, however we must NOT
      // take over the topology "pair" from the result as the initial topology doest not
      // reflect the actual initial topology before we made our first changes.
      //
      // There is no better way to somehow always guess the initial topology we want to revert to.
      // The user could have switched topology when the stream was paused, then technically we could
      // try to switch back to that topology. However, the display could have also turned off and the
      // topology was automatically changed by Windows. In this case we don't want to switch back to
      // that topology since it was not the user's decision.
      //
      // Therefore, we are always sticking with the first initial topology before the first configuration
      // was applied.
      persistent_data_t new_settings { { topology_result->pair } };
      persistent_data_t &current_settings { persistent_data ? *persistent_data : new_settings };
      if (!current_settings.privacy_primary.empty()) current_settings.topology.modified = topology_result->pair.modified;
      const bool should_skip_new_vdd_only_persistence =
        is_vdd_mode &&
        !persistent_data &&
        !pre_saved_initial_topology &&
        is_vdd_only_topology(new_settings.topology.initial, config.device_id);

      const auto persist_settings = [&]() -> apply_result_t {
        if (current_settings.contains_modifications()) {
          if (!persistent_data) {
            if (should_skip_new_vdd_only_persistence) {
              BOOST_LOG(warning) << "VDD mode: refusing to persist current VDD-only topology as the initial restore baseline; continuing without new display restore data.";
              return { apply_result_t::result_e::success };
            }

            persistent_data = std::make_unique<persistent_data_t>(new_settings);
          }

          if (!save_settings(filepath, *persistent_data)) {
            return { apply_result_t::result_e::file_save_fail };
          }
        }
        else if (persistent_data) {
          if (!revert_settings(revert_reason_e::config_cleanup)) {
            // Sanity check, as the revert_settings should always pass
            // at this point since our settings contain no modifications.
            return { apply_result_t::result_e::revert_fail };
          }
        }

        return { apply_result_t::result_e::success };
      };

      // Since we will be modifying system state in multiple steps, we
      // have no choice, but to save any changes we have made so
      // that we can undo them if anything fails.
      auto save_guard = util::fail_guard([&]() {
        persist_settings();  // Ignoring the return value
      });

      // Here each of the handler returns full set of their specific settings for
      // all the displays in the topology.
      //
      // We have the same train of though here as with the topology - if we are
      // controlling some parts of the display settings, we are taking what
      // we have before any modification by us are sticking with it until we
      // release the control.
      //
      // Also, since we keep settings for all the displays (not only the ones that
      // we modify), we can use these settings as a base that will revert whatever
      // we did before if we are re-applying settings with different configuration.
      //
      // User modified the resolution manually? Well, he shouldn't have. If we
      // are responsible for the resolution, then hands off! Initial settings
      // will be re-applied when the paused session is resumed.

      const auto original_primary_display { handle_primary_display_configuration(config, current_settings.original_primary_display, topology_result->metadata) };
      if (!original_primary_display) {
        // Error already logged
        return { apply_result_t::result_e::primary_display_fail };
      }
      if (current_settings.privacy_primary.empty()) current_settings.original_primary_display = *original_primary_display;

      auto original_modes { handle_display_mode_configuration(config.resolution, config.refresh_rate, current_settings.original_modes, topology_result->metadata) };
      if (!original_modes) {
        // Error already logged
        return { apply_result_t::result_e::modes_fail };
      }
      filter_persisted_modes(*original_modes, current_settings.topology.modified, config::video.vdd_keep_enabled, is_vdd_entry);
      current_settings.original_modes = std::move(*original_modes);

      // 如果有HDR切换操作，等待其他操作稳定后再进行HDR切换
      if (config.change_hdr_state) {
        BOOST_LOG(info) << "检测到HDR切换操作，等待其他显示器操作稳定...";
        if (!wait_for_display_stability(topology_result->metadata)) {
          BOOST_LOG(warning) << "显示器稳定检查未完全通过，但继续执行HDR切换";
        }
      }

      const auto original_hdr_states { handle_hdr_state_configuration(config.change_hdr_state, current_settings.original_hdr_states, topology_result->metadata, force_commit_device_id) };
      if (!original_hdr_states) {
        // Error already logged
        return { apply_result_t::result_e::hdr_states_fail };
      }
      current_settings.original_hdr_states = *original_hdr_states;
      std::erase_if(current_settings.original_hdr_states, is_vdd_entry);

      // Windows can select a new recommended DPI when the mode changes.
      // Restore the old percentage on the replacement source after mode and HDR setup.
      if (config.inherited_vdd_scale_percent) {
        const auto scale = w_utils::get_display_scale_info({}, config.device_id);
        if (!scale || scale->current_scale_percent != config.inherited_vdd_scale_percent) {
          const auto result = w_utils::set_display_scale({}, config.device_id, *config.inherited_vdd_scale_percent);
          if (!result.success || !result.effective_immediately) {
            BOOST_LOG(warning) << "Could not restore the persistent VDD scale to "
                               << *config.inherited_vdd_scale_percent << "%: " << result.message;
          }
        }
      }

      const bool wants_physical_profile = client_hdr_enabled &&
                                          !is_vdd_mode &&
                                          profile_setting.policy == color_profile::profile_policy_e::apply;
      const bool existing_profile_matches = current_settings.color_profile &&
                                            wants_physical_profile &&
                                            current_settings.color_profile->device_id == config.device_id &&
                                            current_settings.color_profile->applied_profile == *profile_setting.profile;

      if (current_settings.color_profile && !existing_profile_matches) {
        if (!win_color_profile::restore(*current_settings.color_profile)) {
          return { apply_result_t::result_e::color_profile_fail };
        }
        current_settings.color_profile.reset();
      }

      if (profile_setting.policy == color_profile::profile_policy_e::apply && is_vdd_mode) {
        BOOST_LOG(info) << "Ignoring physical-display ICC override for VDD; client luminance capabilities are programmed directly into the virtual display";
      }

      if (is_vdd_mode && !hdr::apply_vdd_calibration(session, config.device_id)) {
        return { apply_result_t::result_e::color_profile_fail };
      }

      if (wants_physical_profile) {
        if (!current_settings.color_profile) {
          current_settings.color_profile = win_color_profile::snapshot(config.device_id, *profile_setting.profile);
          if (!current_settings.color_profile) {
            return { apply_result_t::result_e::color_profile_fail };
          }

          // Persist the restore snapshot before changing Windows color state.
          if (const auto persist_result = persist_settings(); !persist_result) {
            return persist_result;
          }
        }

        if (!win_color_profile::apply(*current_settings.color_profile)) {
          return { apply_result_t::result_e::color_profile_fail };
        }
      }

      save_guard.disable();
      return persist_settings();
    } };

    BOOST_LOG(info) << "Applying configuration to the display device.";
    const bool display_may_change { config.device_prep == parsed_config_t::device_prep_e::ensure_only_display };
    if (display_may_change && !audio_data) {
      // It is very likely that in this situation our "current" audio device will be gone, so we
      // want to capture the audio sink immediately and extend the audio session until we revert our changes.
      capture_audio_sink();
    }

    const auto result { do_apply_config(config) };
    if (result) {
      if (!display_may_change && audio_data) {
        // Just to be safe in the future when the video config can be reloaded
        // without Sunshine restarting, we should clean up, because in this situation
        // we have had to revert the changes that turned off other displays. Thus, extending
        // the session for a display that again exist is pointless.
        release_audio_sink();
      }
    }

    if (!result) {
      BOOST_LOG(error) << "Failed to configure display:\n"
                       << result.get_error_message();
    }
    else {
      BOOST_LOG(info) << "Display device configuration applied.";
    }
    return result;
  }

  bool
  settings_t::revert_settings(revert_reason_e reason, bool skip_vdd_destroy) {
    static const char *reason_strs[] = { "串流结束", "拓扑切换", "配置清理", "重置持久化" };
    const char *reason_str = reason_strs[static_cast<int>(reason)];
    BOOST_LOG(info) << "正在恢复显示设备设置 (原因: " << reason_str << ")";

    // 加载持久化设置数据
    if (!persistent_data) {
      BOOST_LOG(info) << "加载显示设备持久化设置";
      persistent_data = load_settings(filepath);
    }

    // 如果存在持久化数据，尝试恢复设置
    if (persistent_data) {
      // 尝试恢复设置
      bool data_updated { false };
      // A previous process may have exited between changing the layout and recording its final topology.
      if (!persistent_data->privacy_primary.empty() && is_topology_the_same(persistent_data->topology.initial, persistent_data->topology.modified)) {
        const auto live = get_current_topology();
        if (live.empty()) return false;
        persistent_data->topology.modified = live;
      }
      bool success = try_revert_settings(*persistent_data, data_updated, skip_vdd_destroy);
      if (!success) {
        if (data_updated) {
          save_settings(filepath, *persistent_data);  // Best effort; retain remaining restore state for retry.
        }
        BOOST_LOG(error) << "恢复显示设备设置失败！如有异常请尝试关闭基地显示器，或手动修改系统显示设置~";
        return false;
      }

      // 清理持久化数据
      remove_file(filepath);
      persistent_data = nullptr;

      // 释放音频数据
      if (reason != revert_reason_e::topology_switch) {
        release_audio_sink();
      }

      BOOST_LOG(info) << "显示设备配置已恢复";
    }
    return true;
  }

  void
  settings_t::reset_persistence() {
    BOOST_LOG(info) << "Purging persistent display device data (trying to reset settings one last time).";
    if (persistent_data && !revert_settings(revert_reason_e::persistence_reset)) {
      BOOST_LOG(info) << "Failed to revert settings - proceeding to reset persistence.";
    }

    remove_file(filepath);
    persistent_data = nullptr;

    release_audio_sink();
  }

  bool
  settings_t::has_persistent_data() const {
    return persistent_data != nullptr;
  }

  bool
  settings_t::is_vdd_in_initial_topology() const {
    if (!persistent_data) {
      return false;
    }

    for (const auto &group : persistent_data->topology.initial) {
      for (const auto &device_id : group) {
        const auto friendly_name = get_display_friendly_name(device_id);
        if (friendly_name == ZAKO_NAME) {
          return true;
        }
      }
    }
    return false;
  }

  void
  settings_t::remove_vdd_from_initial_topology(const std::string &vdd_id) {
    if (!persistent_data) {
      return;
    }

    // Remove from initial topology
    for (auto &group : persistent_data->topology.initial) {
      group.erase(
        std::remove(group.begin(), group.end(), vdd_id),
        group.end());
    }

    // Remove from modified topology
    for (auto &group : persistent_data->topology.modified) {
      group.erase(
        std::remove(group.begin(), group.end(), vdd_id),
        group.end());
    }

    // Remove VDD from HDR states (avoid trying to restore HDR for destroyed VDD)
    if (persistent_data->original_hdr_states.erase(vdd_id) > 0) {
      BOOST_LOG(debug) << "Removed VDD from original_hdr_states: " << vdd_id;
    }

    // Remove VDD from display modes (avoid trying to restore mode for destroyed VDD)
    if (persistent_data->original_modes.erase(vdd_id) > 0) {
      BOOST_LOG(debug) << "Removed VDD from original_modes: " << vdd_id;
    }

    // Save updated persistent data
    save_settings(filepath, *persistent_data);
  }

  void
  settings_t::replace_vdd_id(const std::string &old_id, const std::string &new_id) {
    if (!persistent_data) {
      return;
    }

    persistent_data->replace_vdd_id(old_id, new_id);
    // Save updated persistent data
    save_settings(filepath, *persistent_data);
  }

}  // namespace display_device
