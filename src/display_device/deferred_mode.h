#pragma once

#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "src/streaming/display_mode_gate.h"

namespace display_device {
  // Called only once CCD is accessible. Time spent locked costs no attempts.
  struct deferred_mode_t {
    enum class result_e {
      stale,
      unchanged,
      applied,
      retry,
      failed,
    };

    std::string client_id;
    std::string vdd_id;
    std::weak_ptr<std::atomic_bool> owner;
    int attempts_left = 3;

    bool
    owner_active() const {
      const auto alive = owner.lock();
      return alive && alive->load();
    }

    template <class Apply>
    result_e
    apply_when_released(streaming::display_mode_gate_t &gate, std::string_view current_client,
      std::string_view current_vdd, std::optional<bool> needed, Apply &&apply) {
      if (!owner_active() || (!vdd_id.empty() && (client_id != current_client || vdd_id != current_vdd))) {
        return result_e::stale;
      }
      // An unreadable mode consumes a retry without interrupting capture.
      if (needed == false) return result_e::unchanged;
      bool disconnected = false;
      const bool changed = needed.has_value() && gate.try_change(std::chrono::seconds(2), [&]() -> std::optional<bool> {
        disconnected = !owner_active();
        if (disconnected) return std::nullopt;
        return apply();
      });
      if (disconnected) return result_e::stale;
      if (changed) return result_e::applied;
      return --attempts_left > 0 ? result_e::retry : result_e::failed;
    }
  };
}  // namespace display_device
