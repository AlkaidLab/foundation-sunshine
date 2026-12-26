#pragma once

#include <string_view>

#include "vdd_unreachable.h"

namespace display_device::vdd_capability {

  inline constexpr int capability_version = 1;

  enum class state_e {
    ready,
    driver_missing,
    driver_unreachable,
    unsupported_platform,
  };

  /**
   * Return the current host-side VDD readiness without creating or destroying
   * a virtual display.
   */
  state_e
  query_state();

  struct detail_t {
    state_e state = state_e::unsupported_platform;
    unreachable_t unreachable;  ///< Only meaningful when state is driver_unreachable.
    bool control_available = false;
  };

  /** The state together with what made it driver_unreachable (the preflight tells the person which). */
  detail_t
  query_detail();

  /**
   * @brief Whether a stream start should ask again before it reports the driver unreachable.
   * @details A driver that Windows lists as healthy (problem code 0) while its control interface does
   *          not answer is usually busy: DESTROYMONITOR from the session that has just ended is still
   *          being processed when a client reconnects within a second, and the ping fails although
   *          nothing is broken. The other causes (reboot required, not running, status unknown)
   *          do not clear in a moment.
   */
  constexpr bool
  control_interface_may_answer_later(const detail_t &detail) {
    return detail.state == state_e::driver_unreachable &&
           detail.unreachable.cause == unreachable_cause_e::control_interface;
  }

  std::string_view
  to_string(state_e state);

}  // namespace display_device::vdd_capability
