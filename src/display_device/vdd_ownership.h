#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace display_device {
  // All operations run under the display session mutex. The driver's device
  // ID may be reused across an arbitrarily late tray confirmation dialog.
  class tray_vdd_owner_t {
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

  // Recovery may only reuse an already isolated VDD. Never change capture
  // target, bypass artwork, or rebuild a display while its baseline is pending.
  template<class Devices, class Topology>
  bool
  is_isolated_vdd(const Devices &devices, const Topology &active, const std::string &vdd_name) {
    return devices && devices->size() == 1 && devices->begin()->second.friendly_name == vdd_name &&
           !devices->begin()->first.empty() && active == Topology { { devices->begin()->first } };
  }
}  // namespace display_device
