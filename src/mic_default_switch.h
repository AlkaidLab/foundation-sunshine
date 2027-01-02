/**
 * @file src/mic_default_switch.h
 * @brief Ownership of Windows default capture roles across microphone sessions.
 */
#pragma once

#include <array>
#include <optional>
#include <string>

namespace mic_default_switch {
  class assignment_t {
  public:
    static constexpr int role_count = 3;

    // Snapshot every role before the first write. Windows can move more than one
    // role with a single change. Never switch if we cannot undo the change.
    template <class Read, class Set>
    bool
    assign(const std::wstring &target, Read read, Set set) {
      decltype(originals) current;
      for (int role = 0; role < role_count; ++role) {
        current[role] = read(role);
        if (!current[role]) {
          return false;
        }
      }

      // A fast reconnect may find the previous virtual mic still selected.
      // Only those roles inherit the pending restore.
      for (int role = 0; role < role_count; ++role) {
        if (!originals[role] || *current[role] != assigned) {
          originals[role] = current[role];
        }
        if (*originals[role] == target) {
          originals[role].reset();
        }
      }
      assigned = target;
      for (int role = 0; role < role_count; ++role) {
        if (*current[role] != target && !set(role, target)) {
          return false;
        }
      }
      return true;
    }

    // Also used to roll back a partially successful assignment. Retire each
    // completed role so later retries cannot overwrite a user's new choice.
    template <class Read, class Set>
    bool
    restore(Read read, Set set) {
      bool complete = true;
      for (int role = 0; role < role_count; ++role) {
        auto &original = originals[role];
        if (!original) {
          continue;
        }
        const auto current = read(role);
        if (!current || (*current == assigned && !set(role, *original))) {
          complete = false;
          continue;
        }
        original.reset();
      }
      if (complete) {
        assigned.clear();
      }
      return complete;
    }

  private:
    std::wstring assigned;
    std::array<std::optional<std::wstring>, role_count> originals;
  };
}  // namespace mic_default_switch
