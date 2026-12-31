/**
 * @file src/telemetry/remote.h
 * @brief Host-only remote access observations. No endpoint, credential or device identifier crosses this boundary.
 */
#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <string_view>

namespace telemetry::remote {
  enum class method_e { lan, invite, overlay, unknown };
  enum class path_e { unknown, lan, wan, easytier, other_overlay, usb };

  constexpr std::string_view
  path_name(path_e path) {
    switch (path) {
      case path_e::lan: return "lan";
      case path_e::wan: return "wan";
      case path_e::easytier: return "easytier";
      case path_e::other_overlay: return "other_overlay";
      case path_e::usb: return "usb";
      default: return "unknown";
    }
  }

  enum class action_e {
    config, invite_created, invite_cancelled, invite_expired, invite_replaced, invite_used,
    approval_requested, approval_accepted, approval_timeout, approval_undone,
    enrollment_success, enrollment_failed, device_paused, device_resumed,
    core_start, core_exit, core_recovery, credential_refresh
  };

  struct observation_t {
    action_e action;
    method_e method = method_e::unknown;
    bool success = true;
    std::chrono::milliseconds elapsed {};
    bool enabled = false;
    std::size_t nodes = 0;
    std::size_t devices = 0;
  };

  // Like the frame hooks, the standalone remote-connection tests need no sender.
  using observer_t = void (*)(const observation_t &) noexcept;
  inline std::atomic<observer_t> observer { nullptr };

  inline void
  record(const observation_t &observation) noexcept {
    if (const auto fn = observer.load(std::memory_order_acquire)) fn(observation);
  }

  inline void
  operation(action_e action, bool success, std::chrono::steady_clock::time_point start) noexcept {
    record({ action, method_e::unknown, success,
             std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start) });
  }
}  // namespace telemetry::remote
