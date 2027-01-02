#pragma once

#include "display_device.h"

namespace display_device {
  inline std::string
  select_artwork_display(const device_info_map_t &devices, const std::string &requested_id) {
    std::string secondary;
    for (const auto &[id, device] : devices) {
      if (!device.physical_artwork_output) continue;
      if (!requested_id.empty()) {
        // ensure_active can activate a named, connected monitor.
        if (id == requested_id) return id;
      }
      else if (device.device_state == device_state_e::primary) {
        return id;
      }
      else if (device.device_state == device_state_e::active && secondary.empty()) {
        secondary = id;
      }
    }
    return secondary;
  }
}  // namespace display_device
