#pragma once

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
    int attempts_left = 3;

    template <class Active, class Apply>
    result_e
    apply_when_released(streaming::display_mode_gate_t &gate, std::string_view current_client,
      std::string_view current_vdd, std::optional<bool> needed, Active &&active, Apply &&apply) {
      if (!vdd_id.empty() && (client_id != current_client || vdd_id != current_vdd)) {
        return result_e::stale;
      }
      // An unreadable mode consumes a retry without interrupting capture.
      if (needed == false) return result_e::unchanged;
      bool disconnected = false;
      const bool changed = needed.has_value() && gate.try_change(std::chrono::seconds(2), [&]() {
        disconnected = !active();
        return !disconnected && apply();
      });
      if (disconnected) return result_e::stale;
      if (changed) return result_e::applied;
      return --attempts_left > 0 ? result_e::retry : result_e::failed;
    }
  };
}  // namespace display_device
