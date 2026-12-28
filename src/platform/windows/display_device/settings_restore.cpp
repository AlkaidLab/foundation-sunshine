// standard includes
#include <algorithm>

// local includes
#include "settings_restore.h"
#include "src/display_device/to_string.h"
#include "src/logging_severity.h"  // boost-log-sources-1.92-20261121, Logging sources.

namespace display_device {
  bool
  complete_mode_baseline(device_display_mode_map_t &baseline, std::unordered_set<std::string> active_ids) {
    for (const auto &[id, mode] : baseline) active_ids.erase(id);
    if (active_ids.empty()) return true;
    auto missing = get_current_display_modes(active_ids);
    if (missing.size() != active_ids.size()) return false;
    baseline.merge(missing);
    return true;
  }

  namespace {

    /**
     * @brief Keep snapshots that can be restored without changing the live topology.
     */
    void
    keep_live_settings(display_restore_state_t &data, const active_topology_t &current_topology, bool &data_modified) {
      const auto active_ids = get_device_ids_from_topology(current_topology);
      const bool removed_hdr = std::erase_if(data.original_hdr_states, [&](const auto &entry) {
        return !active_ids.contains(entry.first);
      }) != 0;

      // A clone group shares a source mode. Only restore a group's modes if its
      // membership is unchanged and we have a snapshot for every member.
      // ms-setdisplayconfig-20261121, Remarks (shared source modes).
      std::unordered_set<std::string> restorable_modes;
      for (const auto &group : current_topology) {
        const bool same_group = std::ranges::any_of(data.topology.modified, [&](const auto &saved_group) {
          return std::is_permutation(group.begin(), group.end(), saved_group.begin(), saved_group.end());
        });
        if (same_group && std::ranges::all_of(group, [&](const auto &id) { return data.original_modes.contains(id); })) {
          restorable_modes.insert(group.begin(), group.end());
        }
      }
      const bool removed_modes = std::erase_if(data.original_modes, [&](const auto &entry) {
        return !restorable_modes.contains(entry.first);
      }) != 0;

      if (removed_hdr || removed_modes) {
        BOOST_LOG(info) << "Skipping saved display settings that do not match the active display paths";
        data_modified = true;
      }
    }

  }  // namespace

  void
  to_json(nlohmann::json &json, const display_restore_state_t &data) {
    json = {
      { "topology", data.topology },
      { "original_primary_display", data.original_primary_display },
      { "original_modes", data.original_modes },
      { "original_hdr_states", data.original_hdr_states },
    };
    // Keep the original key so an older host can still recognize the protected layout.
    if (!data.exclusive_primary.empty()) json["privacy_primary"] = data.exclusive_primary;
    if (data.ordinary_vdd) json["ordinary_vdd"] = true;
    if (data.vdd_cleanup_pending) json["vdd_cleanup_pending"] = true;
    if (!data.cleanup_vdd_id.empty()) json["cleanup_vdd_id"] = data.cleanup_vdd_id;
  }

  void
  from_json(const nlohmann::json &json, display_restore_state_t &data) {
    json.at("topology").get_to(data.topology);
    json.at("original_primary_display").get_to(data.original_primary_display);
    json.at("original_modes").get_to(data.original_modes);
    json.at("original_hdr_states").get_to(data.original_hdr_states);
    data.exclusive_primary = json.value("privacy_primary", std::string {});
    // Legacy snapshots belong to explicit physical-screen protection.
    data.ordinary_vdd = !data.exclusive_primary.empty() && json.value("ordinary_vdd", false);
    data.vdd_cleanup_pending = !data.exclusive_primary.empty() && json.value("vdd_cleanup_pending", false);
    data.cleanup_vdd_id = json.value("cleanup_vdd_id", std::string {});
  }

  bool
  display_restore_state_t::capture_exclusive_baseline(const active_topology_t &live, const device_info_map_t &devices, const std::string &vdd_name, bool explicit_privacy) {
    // Windows can change the active paths between the two CCD reads. Never
    // commit a partial desktop or replace a previous baseline with the VDD.
    const auto active = get_device_ids_from_topology(live);
    std::string primary;
    bool has_original = false;
    for (const auto &[id, device] : devices) {
      if (active.contains(id) != (device.device_state != device_state_e::inactive)) return false;
      if (primary.empty() && device.device_state == device_state_e::primary) primary = id;
      if (active.contains(id) && device.friendly_name != vdd_name) has_original = true;
    }
    if (primary.empty() || !std::ranges::all_of(active, [&](const auto &id) { return devices.contains(id); })) return false;
    // Never downgrade a previous explicit privacy request on an ordinary Resume.
    const bool protected_baseline = !exclusive_primary.empty() && !ordinary_vdd;
    const auto previous = get_device_ids_from_topology(topology.initial);
    const bool vdd_only = previous.size() == 1 && devices.contains(*previous.begin()) &&
                          devices.at(*previous.begin()).friendly_name == vdd_name;
    if (previous.empty() || vdd_only) {
      // Explicit off mode releases a privacy lease even without a video
      // handshake. Record the existing VDD as an original member for that
      // rollback. An ordinary VDD-only request has no desktop to switch.
      if (!has_original && !explicit_privacy) return true;
      topology.initial = live;
      exclusive_primary = primary;
    }
    topology.modified = live;
    ordinary_vdd = !explicit_privacy && !protected_baseline;
    if (exclusive_primary.empty()) {
      const auto initial_ids = get_device_ids_from_topology(topology.initial);
      const bool saved_primary_available = initial_ids.contains(original_primary_display) && devices.contains(original_primary_display);
      exclusive_primary = saved_primary_available ? original_primary_display : primary;
    }
    original_primary_display.clear();
    return true;
  }

  bool
  display_restore_state_t::keep_vdd_in_topology(const device_info_map_t &devices, const std::string &vdd_name, bool resident) const {
    if (exclusive_primary.empty()) return resident && is_topology_the_same(topology.initial, topology.modified);
    if (resident) return true;
    // An active Zako in the original desktop belongs to the user. A monitor
    // merely installed but inactive at capture is not an original output.
    const auto initial = get_device_ids_from_topology(topology.initial);
    return std::ranges::any_of(devices, [&](const auto &entry) {
      return entry.second.friendly_name == vdd_name && initial.contains(entry.first);
    });
  }

  bool
  display_restore_state_t::restore_exclusive(const std::string &vdd_name, vdd_cleanup_e cleanup,
    const std::function<bool()> &restore_layout, const std::function<bool()> &save_progress,
    const std::function<bool()> &remove_vdd) {
    const auto initial = get_device_ids_from_topology(topology.initial);
    const auto original_active = [&](const device_info_map_t &devices) {
      return std::ranges::any_of(devices, [&](const auto &entry) {
        const auto &[id, device] = entry;
        return initial.contains(id) && device.friendly_name != vdd_name && device.device_state != device_state_e::inactive;
      });
    };
    const auto is_vdd = [&](const auto &entry) { return entry.second.friendly_name == vdd_name; };
    if (!vdd_cleanup_pending) {
      // A failed handoff can send cleanup back to layout restoration.
      // If the target has since departed, leave the new desktop alone.
      if (!cleanup_vdd_id.empty()) {
        const auto live = enum_available_devices_checked();
        if (!live) return false;
        if (!live->contains(cleanup_vdd_id) && original_active(*live)) return true;
      }
      // A crash between the switch and apply_config leaves both saved layouts
      // equal. Only the current CCD layout tells us what must be undone.
      if (is_topology_the_same(topology.initial, topology.modified)) {
        const auto live = get_current_topology();
        if (live.empty()) return false;
        topology.modified = live;
      }
      if (!restore_layout()) return false;
    }

    // One checked read covers both the original display and the VDD. An
    // unrelated hotplug or a failed query cannot authorize removal.
    const auto devices = enum_available_devices_checked();
    if (!devices || devices->empty()) return false;
    const auto vdd = std::ranges::find_if(*devices, is_vdd);
    // Older physical-screen snapshots may contain only a headless VDD.
    if (vdd != devices->end() && initial.size() == 1 && initial.contains(vdd->first)) return true;
    // DESTROYMONITOR has no target parameter. A tray-created replacement may
    // share the same friendly name. Never switch it off on a subsequent retry.
    if (vdd != devices->end()) {
      if (std::ranges::count_if(*devices, is_vdd) != 1) return false;
      const bool replacement = cleanup_vdd_id.empty() ?
                                 vdd_cleanup_pending && !get_device_ids_from_topology(topology.modified).contains(vdd->first) :
                                 vdd->first != cleanup_vdd_id;
      if (replacement) return original_active(*devices);
    }
    const bool temporary = vdd != devices->end() && !keep_vdd_in_topology(*devices, vdd_name, cleanup == vdd_cleanup_e::keep);
    if (!original_active(*devices) || (temporary && vdd->second.device_state != device_state_e::inactive)) {
      // Hotplug can undo the successful switch while cleanup is pending.
      vdd_cleanup_pending = false;
      return false;
    }
    if (!temporary || cleanup == vdd_cleanup_e::handoff) return true;
    if (!vdd_cleanup_pending || cleanup_vdd_id.empty()) {
      cleanup_vdd_id = vdd->first;
      vdd_cleanup_pending = true;
      if (!save_progress()) {
        vdd_cleanup_pending = false;
        return false;
      }
    }
    if (!remove_vdd()) return false;
    const auto remaining = enum_available_devices_checked();
    return remaining && original_active(*remaining) && std::ranges::none_of(*remaining, is_vdd);
  }

  void
  display_restore_state_t::replace_vdd_id(const std::string &old_id, const std::string &new_id) {
    if (exclusive_primary == old_id) exclusive_primary = new_id;
    if (original_primary_display == old_id) original_primary_display = new_id;
    // Replace in initial topology
    for (auto &group : topology.initial) {
      std::replace(group.begin(), group.end(), old_id, new_id);
    }

    // Replace in modified topology
    for (auto &group : topology.modified) {
      std::replace(group.begin(), group.end(), old_id, new_id);
    }

    // Replace VDD ID in HDR states map
    if (auto it = original_hdr_states.find(old_id); it != original_hdr_states.end()) {
      auto hdr_value = it->second;
      original_hdr_states.erase(it);
      original_hdr_states[new_id] = hdr_value;
    }

    // Replace VDD ID in display modes map
    if (auto it = original_modes.find(old_id); it != original_modes.end()) {
      auto mode_value = it->second;
      original_modes.erase(it);
      original_modes[new_id] = mode_value;
    }
  }

  display_restore_result_t
  restore_display_settings(display_restore_state_t &data, const topology_pair_t &restore_topology, bool &data_modified) {
    if (!data.exclusive_primary.empty() && !data.original_primary_display.empty()) {
      // Earlier exclusive snapshots also stored this in the working topology.
      // It can only be made primary after re-enabling its physical output.
      data.original_primary_display.clear();
      data_modified = true;
    }
    const bool topology_changed = !is_topology_the_same(data.topology.initial, data.topology.modified);
    const bool restore_settings = !data.original_primary_display.empty() || !data.original_modes.empty() || !data.original_hdr_states.empty();
    if (!topology_changed && !restore_settings && data.exclusive_primary.empty()) {
      return {};
    }

    display_restore_result_t result { get_current_topology(), {} };
    const auto switch_topology = [&](const active_topology_t &topology) {
      if (!set_topology(topology)) {
        return false;
      }
      result.newly_enabled_devices.merge(get_newly_enabled_devices_from_topology(result.active_topology, topology));
      result.active_topology = topology;
      return true;
    };

    const auto restore_primary = [](const std::string &id) {
      if (is_primary_device(id) || set_as_primary_device(id)) {
        return true;
      }
      const auto devices = enum_available_devices_checked();
      if (devices && !devices->contains(id)) {
        BOOST_LOG(info) << "Saved primary display disconnected during restoration: " << id;
        return true;
      }
      return false;
    };

    if (restore_settings) {
      const bool restore_working_layout = topology_changed && is_topology_valid(restore_topology.modified);
      if (!topology_changed) {
        // The live CCD paths can change independently through hot plug (ms-ccd-20261121, user-mode CCD).
        // QueryDisplayConfig reports them separately from possible paths (ms-querydisplayconfig-20261121, Parameters).
        if (result.active_topology.empty()) {
          result.success = false;
          return result;
        }
        keep_live_settings(data, result.active_topology, data_modified);
      }
      else if (!restore_working_layout) {
        BOOST_LOG(warning) << "Modified topology invalid, skipping restoration of HDR and display modes";
        data.original_hdr_states.clear();
        data.original_modes.clear();
        data_modified = true;
      }
      else if (!switch_topology(restore_topology.modified)) {
        BOOST_LOG(error) << "Cannot switch to the topology to undo changes!";
        result.success = false;
      }

      const auto restore = [&](auto &saved, auto setter, const char *label) {
        if (saved.empty()) {
          return;
        }
        BOOST_LOG(info) << "Changing back " << label << " to: " << to_string(saved);
        if (setter(saved)) {
          saved.clear();
          data_modified = true;
        }
        else {
          result.success = false;
        }
      };

      if (result.success) {
        restore(data.original_hdr_states, set_hdr_states, "the HDR states");
        restore(data.original_modes, set_display_modes, "the display modes");
        // The primary was captured on the working layout. Restore it there if active.
        auto &primary = data.original_primary_display;
        if (restore_working_layout && !primary.empty() && get_device_ids_from_topology(result.active_topology).contains(primary)) {
          if (restore_primary(primary)) {
            primary.clear();
            data_modified = true;
          }
          else {
            result.success = false;
          }
        }
      }
    }

    if (topology_changed) {
      if (is_topology_valid(restore_topology.initial)) {
        BOOST_LOG(info) << "Changing display topology back to: " << to_string(restore_topology.initial);
        if (switch_topology(restore_topology.initial)) {
          data_modified = true;
        }
        else {
          BOOST_LOG(error) << "Failed to switch back to the initial topology!";
          result.success = false;
        }
      }
      else {
        BOOST_LOG(warning) << "Initial topology invalid (VDD may have been removed), keeping current topology";
      }
    }
    // The original primary may only become active after reinstating the initial topology.
    const bool exclusive_restore = !data.exclusive_primary.empty();
    auto &saved_primary = exclusive_restore ? data.exclusive_primary : data.original_primary_display;
    if (result.success && !saved_primary.empty() &&
        (!exclusive_restore || get_device_ids_from_topology(restore_topology.initial).contains(saved_primary))) {
      const bool primary_active = get_device_ids_from_topology(result.active_topology).contains(saved_primary);
      if (!primary_active) {
        BOOST_LOG(info) << "Skipping saved primary absent from the restored topology: " << saved_primary;
      }
      else if (!restore_primary(saved_primary)) {
        result.success = false;
        return result;
      }
      // Keep exclusive metadata until the caller finishes the full restore.
      if (!exclusive_restore) {
        saved_primary.clear();
        data_modified = true;
      }
    }

    return result;
  }

}  // namespace display_device
