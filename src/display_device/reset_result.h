#pragma once

namespace display_device {
  enum class reset_result_e { completed, pending, busy, failed };

  constexpr const char *
  reset_result_name(reset_result_e result) {
    switch (result) {
      case reset_result_e::completed: return "completed";
      case reset_result_e::pending: return "pending";
      case reset_result_e::busy: return "busy";
      default: return "failed";
    }
  }
}  // namespace display_device
