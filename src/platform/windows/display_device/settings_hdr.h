#pragma once

// standard includes
#include <iterator>
#include <string>

// local includes
#include "settings_topology.h"

namespace display_device {

  /**
   * @brief Compute the new HDR states based on the information we have.
   * @param change_hdr_state HDR state value from the configuration.
   * @param original_hdr_states Original HDR states (the ones before our first modification or from current topology)
   *                            that we use as a base we will apply changes to.
   * @param metadata The current metadata that we are evaluating.
   * @return New HDR states for the topology.
   */
  inline hdr_state_map_t
  determine_new_hdr_states(const boost::optional<bool> &change_hdr_state, const hdr_state_map_t &original_hdr_states, const topology_metadata_t &metadata) {
    hdr_state_map_t new_states { original_hdr_states };

    if (change_hdr_state) {
      const hdr_state_e final_state { *change_hdr_state ? hdr_state_e::enabled : hdr_state_e::disabled };
      const auto try_update_new_state = [&new_states, final_state](const std::string &device_id) {
        // A missing entry means the display does not support HDR (checked
        // reads omit it); do not insert an `unknown` target for it.
        const auto current_it = new_states.find(device_id);
        if (current_it == std::end(new_states) || current_it->second == hdr_state_e::unknown) {
          return;
        }

        current_it->second = final_state;
      };

      if (metadata.primary_device_requested) {
        // No device has been specified, so if they're all are primary devices
        // we need to apply the HDR state change to all duplicates
        for (const auto &device_id : metadata.duplicated_devices) {
          try_update_new_state(device_id);
        }
      }
      else {
        // Even if we have duplicate devices, their HDR states may differ
        // and since the device was specified, let's apply the HDR state
        // only to the specified device.
        try_update_new_state(metadata.duplicated_devices.front());
      }
    }

    return new_states;
  }

  /**
   * @brief Select the HDR states that actually need to be written.
   * @param current Current HDR states.
   * @param target Requested HDR states.
   * @param force_commit_device_id Device whose state must be written even when it already matches (fresh VDD).
   * @return HDR states to commit.
   */
  inline hdr_state_map_t
  changed_hdr_states(const hdr_state_map_t &current, const hdr_state_map_t &target, const std::string &force_commit_device_id = {}) {
    hdr_state_map_t changed;
    for (const auto &[device_id, target_state] : target) {
      if (target_state == hdr_state_e::unknown) {
        continue;
      }
      const auto current_it = current.find(device_id);
      if (current_it == std::end(current) || current_it->second != target_state || device_id == force_commit_device_id) {
        changed[device_id] = target_state;
      }
    }
    return changed;
  }

}  // namespace display_device