#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>

namespace display_device {
  enum class vdd_close_e { closed, retry, rejected };

  // All operations run under the display session mutex. The driver's device
  // ID may be reused across an arbitrarily late tray or shortcut confirmation.
  class manual_vdd_owner_t {
  public:
    std::uint64_t created() { return ++generation_; }
    void invalidate() { ++generation_; }

    std::optional<vdd_close_e>
    close_blocker(std::optional<std::uint64_t> token, bool keep_enabled, bool busy, bool from_tray) const {
      if (keep_enabled || (token && (*token == 0 || *token != generation_))) return vdd_close_e::rejected;
      if (!busy) return std::nullopt;
      // A tray rollback may wait out a launch that fails before taking over.
      // Remote requests cannot follow a capture switch or a new requester.
      return token && from_tray ? vdd_close_e::retry : vdd_close_e::rejected;
    }

  private:
    std::uint64_t generation_ {};
  };

  enum class vdd_recovery_e { retry, keep, remove, create };

  template<class Devices>
  vdd_recovery_e
  vdd_recovery(const Devices &devices, const std::string &vdd_name, bool keep, bool headless, bool cold_start) {
    if (!devices) return vdd_recovery_e::retry;
    if (devices->empty() && headless && cold_start) return vdd_recovery_e::create;
    if (keep || (headless && devices->size() == 1)) return vdd_recovery_e::keep;
    const bool present = std::ranges::any_of(*devices, [&](const auto &entry) {
      return entry.second.friendly_name == vdd_name;
    });
    return present ? vdd_recovery_e::remove : vdd_recovery_e::keep;
  }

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
