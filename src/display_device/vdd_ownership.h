#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace display_device {
  // All operations run under the display session mutex. The driver's device
  // ID may be reused across an arbitrarily late tray or shortcut confirmation.
  class manual_vdd_owner_t {
  public:
    std::uint64_t created() { return ++generation_; }
    void invalidate() { ++generation_; }

    bool
    can_close(std::optional<std::uint64_t> token, bool busy, bool keep_enabled) const {
      return !busy && !keep_enabled && (!token || (*token != 0 && *token == generation_));
    }

  private:
    std::uint64_t generation_ {};
  };

  // A client can change capture with Ctrl+Alt+Shift+Fn after launch.
  // Only a positively identified non-VDD output permits a remote close.
  template<class Devices>
  bool
  captures_other_display(const Devices &devices, const std::string &active, const std::string &vdd_name) {
    if (!devices || active.empty()) return false;
    bool found = false;
    for (const auto &[id, device] : *devices) {
      if (id != active && device.display_name != active && device.friendly_name != active) continue;
      if (found || device.friendly_name.empty() || device.friendly_name == vdd_name) return false;
      found = true;
    }
    return found;
  }

  // Recovery may only reuse an already isolated VDD. Never change capture
  // target, bypass artwork, or rebuild a display while its baseline is pending.
  template<class Devices, class Topology>
  bool
  is_isolated_vdd(const Devices &devices, const Topology &active, const std::string &vdd_name) {
    return devices && devices->size() == 1 && devices->begin()->second.friendly_name == vdd_name &&
           !devices->begin()->first.empty() && active == Topology { { devices->begin()->first } };
  }
}  // namespace display_device
