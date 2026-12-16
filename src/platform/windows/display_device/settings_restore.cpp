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
  display_restore_state_t::replace_vdd_id(const std::string &old_id, const std::string &new_id) {
    if (privacy_primary == old_id) privacy_primary = new_id;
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
  restore_display_settings(display_restore_state_t &data, const topology_pair_t &restore_topology, bool &data_modified,
                           bool retiring_primary_vdd) {
    if (!data.privacy_primary.empty() && !data.original_primary_display.empty()) {
      // Earlier privacy snapshots also stored this in the working topology.
      // It can only be made primary after re-enabling its physical output.
      data.original_primary_display.clear();
      data_modified = true;
    }
    const bool topology_changed = !is_topology_the_same(data.topology.initial, data.topology.modified);
    // An exclusive desktop may be temporarily absent during unlock or hotplug.
    // Never discard its only snapshot while Windows still exposes just the VDD.
    if (!data.privacy_primary.empty() && !is_topology_valid(restore_topology.initial)) {
      BOOST_LOG(warning) << "Waiting for the original display paths to become available";
      return { {}, {}, false };
    }
    const bool restore_settings = !data.original_primary_display.empty() || !data.original_modes.empty() || !data.original_hdr_states.empty();
    if (!topology_changed && !restore_settings && data.privacy_primary.empty()) {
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
    const bool privacy_restore = !data.privacy_primary.empty();
    auto &saved_primary = privacy_restore ? data.privacy_primary : data.original_primary_display;
    const bool restore_saved_primary = !privacy_restore || (!retiring_primary_vdd &&
      get_device_ids_from_topology(data.topology.initial).contains(saved_primary));
    if (result.success && privacy_restore && restore_saved_primary &&
        !get_device_ids_from_topology(restore_topology.initial).contains(saved_primary)) {
      // Bring back any surviving outputs above, but keep the original snapshot
      // through a partial enumeration during unlock or monitor wake.
      BOOST_LOG(warning) << "Waiting for the saved primary display: " << saved_primary;
      result.success = false;
    }
    if (result.success && !saved_primary.empty() && restore_saved_primary) {
      const bool primary_active = get_device_ids_from_topology(result.active_topology).contains(saved_primary);
      if (!primary_active) {
        BOOST_LOG(info) << "Skipping saved primary absent from the restored topology: " << saved_primary;
      }
      else if (!restore_primary(saved_primary)) {
        result.success = false;
        return result;
      }
      // Keep privacy metadata until the caller finishes the full restore.
      if (!privacy_restore) {
        saved_primary.clear();
        data_modified = true;
      }
    }

    if (result.success && privacy_restore) {
      // Re-read after the primary switch too. A driver can accept a change and
      // subsequently fall back to the VDD as its only active path.
      const auto active = get_device_ids_from_topology(get_current_topology());
      for (const auto &id : get_device_ids_from_topology(restore_topology.initial)) {
        if (!active.contains(id)) {
          BOOST_LOG(warning) << "Original display is still inactive after restore: " << id;
          result.success = false;
          break;
        }
      }
    }
    return result;
  }

}  // namespace display_device
