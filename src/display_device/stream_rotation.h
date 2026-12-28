#pragma once

#include <atomic>
#include <map>
#include <memory>
#include <string>

namespace display_device {
  // Serialized by the display session mutex. A Windows source name (DISPLAYn)
  // can be reassigned to a different VDD, so only retain stable device IDs.
  class stream_rotation_t {
  public:
    using owner_t = std::shared_ptr<const std::atomic_bool>;

    template<class Display>
    bool
    rotate(const owner_t &owner, const Display &display, int angle) {
      if (shutting_down || !owner || !owner->load() || display.device_id.empty()) return false;

      const auto previous = changes.find(display.device_id);
      const int current = display.angle();
      if (current != angle && !display.apply(angle)) return false;

      // The latest successful request owns cleanup. Preserve the original
      // orientation across repeated rotations unless the host changed it.
      const int original = previous != changes.end() && previous->second.applied == current ?
                             previous->second.original : current;
      if (angle == original) {
        changes.erase(display.device_id);
      }
      else {
        changes[display.device_id] = { owner, original, angle };
      }
      return true;
    }

    // Host shutdown restores displays before the RTSP thread has joined.
    void
    shutdown() {
      shutting_down = true;
    }

    // SetDisplayConfig saves the entire active path set, including on rollback.
    // Temporarily remove all owned rotations before taking a mode snapshot.
    template<class Lookup>
    bool
    suspend(Lookup lookup) {
      return reconcile(lookup, action_e::suspend);
    }

    template<class Lookup>
    bool
    resume(Lookup lookup) {
      return reconcile(lookup, action_e::resume);
    }

    template<class Lookup>
    bool
    restore_finished(Lookup lookup) {
      return reconcile(lookup, action_e::cleanup);
    }

    // A hot switch specifies logical dimensions in the rotated desktop.
    bool
    swaps_axes(const std::string &id, const owner_t &owner) const {
      const auto it = changes.find(id);
      if (it == changes.end() || it->second.owner.lock() != owner) return false;
      return it->second.original % 180 != it->second.applied % 180;
    }

    void
    forget(const std::string &id) {
      changes.erase(id);
    }

    // Only an explicit replacement by the same stream inherits the suspended
    // rotation. A different client's VDD must start with its own orientation.
    void
    replace_vdd(const std::string &old_id, const std::string &new_id, const owner_t &owner) {
      if (old_id.empty() || new_id.empty() || old_id == new_id) return;
      auto node = changes.extract(old_id);
      if (!node || !node.mapped().suspended || !owner || !owner->load() || node.mapped().owner.lock() != owner) return;
      node.key() = new_id;
      changes.insert(std::move(node));
    }

    template<class Lookup, class Revert>
    bool
    revert_layout(Lookup lookup, Revert revert) {
      // Restoring the topology can itself make an inaccessible source usable.
      // Never strand a privacy layout behind a failed orientation change.
      restore_finished(lookup);
      return revert();
    }

  private:
    enum class action_e { suspend, resume, cleanup };
    struct change_t {
      std::weak_ptr<const std::atomic_bool> owner;
      int original;
      int applied;
      bool suspended = false;
    };

    template<class Lookup>
    bool
    reconcile(Lookup lookup, action_e action) {
      bool complete = true;
      for (auto it = changes.begin(); it != changes.end();) {
        auto entry = it++;
        auto &[id, change] = *entry;
        const auto owner = change.owner.lock();
        const bool live = !shutting_down && owner && owner->load();
        const bool suspend = action == action_e::suspend;
        if (live && (action == action_e::cleanup || change.suspended == suspend)) continue;
        if (!live && change.suspended) {
          changes.erase(entry);
          continue;
        }
        const auto display = lookup(id);
        // A confirmed departure ends the temporary mode. An unreadable
        // desktop (e.g. during a lock) must instead be retried.
        if (display && display->device_id.empty()) {
          changes.erase(entry);
          continue;
        }
        if (!display || display->device_id != id) {
          complete = false;
          continue;
        }
        // A local change supersedes our request, even during a mode switch.
        if (display->angle() != (change.suspended ? change.original : change.applied)) {
          changes.erase(entry);
          continue;
        }
        if (!display->apply(live && !suspend ? change.applied : change.original)) {
          complete = false;
          continue;
        }
        if (live) change.suspended = suspend;
        else changes.erase(entry);
      }
      return complete;
    }
    std::map<std::string, change_t> changes;
    bool shutting_down = false;
  };
}  // namespace display_device
