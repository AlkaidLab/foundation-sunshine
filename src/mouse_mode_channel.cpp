/**
 * @file src/mouse_mode_channel.cpp
 * @brief See mouse_mode_channel.h.
 */
#include "mouse_mode_channel.h"

#include <atomic>
#include <mutex>
#include <unordered_set>

namespace mouse_mode_channel {
  namespace {
    std::mutex state_mutex;
    std::unordered_set<std::uint32_t> enabled_sessions;
    std::atomic_size_t enabled_session_count { 0 };
    snapshot_t latest;
    std::uint64_t next_revision = 1;

    void
    clear_latest() {
      latest = {};
    }
  }  // namespace

  void
  set_session_enabled(std::uint32_t session_id, bool enabled) {
    std::lock_guard lock(state_mutex);
    const bool was_empty = enabled_sessions.empty();
    if (enabled) {
      enabled_sessions.insert(session_id);
      if (was_empty && !enabled_sessions.empty()) {
        // Wait for the fresh sampling pass to publish the current desktop state.
        clear_latest();
      }
    }
    else {
      enabled_sessions.erase(session_id);
      if (enabled_sessions.empty()) {
        clear_latest();
      }
    }
    enabled_session_count.store(enabled_sessions.size(), std::memory_order_release);
  }

  void
  remove_session(std::uint32_t session_id) {
    set_session_enabled(session_id, false);
  }

  bool
  active() {
    return enabled_session_count.load(std::memory_order_acquire) != 0;
  }

  void
  publish(streaming::mouse_mode_protocol::mode_e mode,
    streaming::mouse_mode_protocol::reason_e reason,
    mouse_mode::detail_reason_e detail) {
    std::lock_guard lock(state_mutex);
    if (enabled_sessions.empty()) {
      return;
    }
    if (latest.valid && latest.mode == mode) {
      latest.reason = reason;
      latest.detail = detail;
      return;
    }

    latest.valid = true;
    latest.mode = mode;
    latest.reason = reason;
    latest.detail = detail;
    latest.revision = next_revision++;
  }

  bool
  copy_latest(std::uint64_t known_revision, snapshot_t &out) {
    std::lock_guard lock(state_mutex);
    if (!latest.valid || latest.revision == known_revision) {
      return false;
    }
    out = latest;
    return true;
  }
}  // namespace mouse_mode_channel
