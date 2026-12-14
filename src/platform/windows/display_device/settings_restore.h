#pragma once

#include <algorithm>

#include "settings_topology.h"

namespace display_device {

  // Deferred writes target exactly one source. A physical clone can only be
  // restored with all its persistent targets. Never save a VDD-only source.
  inline void
  filter_deferred_modes(device_display_mode_map_t &modes, bool keep_vdd, auto is_vdd) {
    if (keep_vdd) {
      if (std::ranges::all_of(modes, is_vdd)) modes.clear();
    }
    else {
      std::erase_if(modes, is_vdd);
    }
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
