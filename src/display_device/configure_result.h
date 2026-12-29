#pragma once

#include <atomic>
#include <memory>
#include <string>

namespace display_device {
  /**
   * @brief Result of trying to prepare display settings for a stream.
   */
  struct display_configure_result_t {
    enum class result_e {
      success,
      deferred_retry,
      baseline_pending,  // Exclusive layout has not been prepared. Do not probe yet.
      vdd_not_installed,
      vdd_unavailable,
      vdd_create_failed,
      parse_fail,
      privacy_screen_fail,
      topology_fail,
      primary_display_fail,
      modes_fail,
      hdr_states_fail,
      file_save_fail,
      revert_fail
    };

    bool retryable() const {
      return result == result_e::deferred_retry || result == result_e::baseline_pending;
    }

    bool can_probe() const {
      return result == result_e::success || result == result_e::deferred_retry;
    }

    explicit
    operator bool() const {
      return can_probe();
    }

    result_e result;
    std::string message;
    std::string hint;
    bool cleanup_on_failure { false };
    std::shared_ptr<std::atomic_bool> privacy_lease {};
    std::string privacy_display_id; /**< The display captured under the privacy lease. */
  };
}  // namespace display_device
