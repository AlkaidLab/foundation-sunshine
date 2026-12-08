#pragma once

#include <string_view>

#include "src/display_device/display_device.h"

namespace platf::dxgi::vdd_capture_policy {
  // The producer discovery currently matches resolution, not an output ID.
  // Require one active Zako output and an unambiguous selected GDI source.
  // In particular, a physical output cloned to the same source must not pass.
  inline bool
  is_direct_target(const display_device::device_info_map_t &devices, std::string_view selected, std::string_view vdd_name) {
    if (selected.empty()) {
      return false;
    }
    unsigned virtual_count = 0;
    bool selected_vdd = false;
    for (const auto &[id, device] : devices) {
      if (device.device_state == display_device::device_state_e::inactive) {
        continue;
      }
      const bool is_vdd = device.friendly_name == vdd_name;
      virtual_count += is_vdd;
      if (device.display_name == selected) {
        if (!is_vdd) return false;  // Includes a physical display cloned to this source.
        selected_vdd = true;
      }
    }
    return virtual_count == 1 && selected_vdd;
  }

}  // namespace platf::dxgi::vdd_capture_policy
