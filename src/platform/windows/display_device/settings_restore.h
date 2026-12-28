#pragma once

#include <algorithm>

#include "settings_topology.h"

namespace display_device {

  // Restoration requires a complete snapshot of each physical clone group.
  // Never persist unrelated VDD-only sources, even in a full desktop snapshot.
  inline void
  filter_persisted_modes(device_display_mode_map_t &modes, const active_topology_t &topology, bool keep_vdd, auto is_vdd) {
    std::unordered_set<std::string> excluded;
    for (const auto &entry : modes) {
      if (is_vdd(entry)) excluded.insert(entry.first);
    }
    if (keep_vdd && !excluded.empty()) {
      for (const auto &group : topology) {
        if (std::ranges::any_of(group, [&](const auto &id) { return modes.contains(id) && !excluded.contains(id); })) {
          for (const auto &id : group) excluded.erase(id);
        }
      }
    }
    for (const auto &id : excluded) modes.erase(id);
  }

  // Deferred writes can leave a baseline for only one clone group.
  bool
  complete_mode_baseline(device_display_mode_map_t &baseline, std::unordered_set<std::string> active_ids);

  struct display_restore_state_t {
    topology_pair_t topology;  // Original and session topologies, including any virtual displays.
    std::string original_primary_display;
    device_display_mode_map_t original_modes;
    hdr_state_map_t original_hdr_states;
    std::string privacy_primary;  // Restore after the original physical outputs are active again.

    // Do not retire the last live source until Windows reports an original output.
    bool handshake_restore_ready(const std::string &vdd_name) const;

    void replace_vdd_id(const std::string &old_id, const std::string &new_id);
  };

  struct display_restore_result_t {
    active_topology_t active_topology;
    std::unordered_set<std::string> newly_enabled_devices;
    bool success = true;
  };

  display_restore_result_t
  restore_display_settings(display_restore_state_t &data, const topology_pair_t &restore_topology, bool &data_modified);

}  // namespace display_device
