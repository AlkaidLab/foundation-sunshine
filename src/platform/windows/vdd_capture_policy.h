#pragma once

#include <string>
#include <string_view>
#include <vector>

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
    unsigned selected_count = 0;
    bool selected_vdd = false;
    for (const auto &[id, device] : devices) {
      if (device.device_state == display_device::device_state_e::inactive) {
        continue;
      }
      const bool is_vdd = device.friendly_name == vdd_name;
      virtual_count += is_vdd;
      if (device.display_name == selected) {
        ++selected_count;
        selected_vdd = is_vdd;
      }
    }
    return virtual_count == 1 && selected_count == 1 && selected_vdd;
  }

  inline bool
  can_try_direct(std::string_view backend, bool runtime_capture, bool dxgi, bool window_capture, bool user_rdp) {
    return dxgi && !window_capture && !user_rdp &&
           (backend == "vdd" || (backend.empty() && runtime_capture));
  }

  inline std::vector<std::string>
  methods(std::string_view backend, bool system_user, bool direct_target) {
    if (backend.empty()) {
      std::vector<std::string> result = system_user ?
        std::vector<std::string> {"ddx"} : std::vector<std::string> {"ddx", "wgc"};
      if (direct_target) {
        result.insert(result.begin(), "vdd");
      }
      return result;
    }
    if (backend == "vdd") {
      return direct_target ? std::vector<std::string> {"vdd", "ddx"} : std::vector<std::string> {"ddx"};
    }
    if (backend == "wgc" && system_user) {
      return {"ddx"};
    }
    return {std::string {backend}};
  }
}  // namespace platf::dxgi::vdd_capture_policy
