/** @file src/streaming/capture_target.h
 * @brief Display actually captured by one video session, read by control requests.
 */
#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace streaming {
  class capture_target_t {
  public:
    void
    set(std::string display_name, std::string device_id = {}) {
      std::lock_guard lock { mutex_ };
      display_name_ = std::move(display_name);
      device_id_ = std::move(device_id);
      ++generation_;
    }

    std::string
    display_name() const {
      std::lock_guard lock { mutex_ };
      return display_name_;
    }

    // Pin only a specific publication, even when Windows reuses DISPLAYn.
    struct rotation_t {
      std::string name;
      std::string device_id;
      std::size_t generation {};
      std::unique_lock<std::mutex> lock;

      bool
      pin(const capture_target_t &target, const std::shared_ptr<const std::atomic_bool> &alive) {
        if (lock.owns_lock()) return lock.mutex() == &target.mutex_ && alive && alive->load();
        std::unique_lock guard { target.mutex_, std::try_to_lock };
        if (!guard || !alive || !alive->load() || name.empty() || device_id.empty() ||
            generation != target.generation_ || name != target.display_name_ || device_id != target.device_id_) return false;
        lock = std::move(guard);
        return true;
      }
    };

    rotation_t
    rotation() const {
      std::lock_guard lock { mutex_ };
      return { display_name_, device_id_, generation_, {} };
    }

    // A transient CCD failure at publication should not disable rotation for
    // the entire stream. Query outside the lock, once per request, and only
    // publish the result back to the same capture instance.
    template<class Resolve>
    rotation_t
    rotation(Resolve resolve) {
      auto snapshot = rotation();
      if (snapshot.name.empty() || !snapshot.device_id.empty()) return snapshot;
      auto id = resolve(snapshot.name);
      std::lock_guard lock { mutex_ };
      if (generation_ != snapshot.generation) return {};
      if (device_id_.empty()) device_id_ = std::move(id);
      snapshot.device_id = device_id_;
      return snapshot;
    }

    void
    clear() {
      set({});
    }

  private:
    mutable std::mutex mutex_;
    std::string display_name_;
    std::string device_id_;
    std::size_t generation_ {};
  };

  struct capture_session_t {
    std::string client_cert_uuid;
    bool running;
    bool control_only;
    std::shared_ptr<capture_target_t> target;
    std::shared_ptr<const std::atomic_bool> display_request_alive {};
  };

  struct capture_target_result_t {
    bool found = false;
    std::shared_ptr<capture_target_t> target;
    std::shared_ptr<const std::atomic_bool> display_request_alive {};
  };

  // First RUNNING video session authenticated by this certificate.
  inline capture_target_result_t
  select_current_capture(const std::vector<capture_session_t> &sessions, std::string_view client_cert_uuid) {
    if (client_cert_uuid.empty()) {
      return {};
    }
    for (const auto &session : sessions) {
      if (session.running && !session.control_only && session.client_cert_uuid == client_cert_uuid) {
        return { true, session.target, session.display_request_alive };
      }
    }
    return {};
  }
}  // namespace streaming
