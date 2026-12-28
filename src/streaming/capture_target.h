/** @file src/streaming/capture_target.h
 * @brief Display actually captured by one video session, read by control requests.
 */
#pragma once

#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace streaming {
  class capture_target_t {
  public:
    void
    set(std::string display_name) {
      std::lock_guard lock { mutex_ };
      display_name_ = std::move(display_name);
    }

    std::string
    display_name() const {
      std::lock_guard lock { mutex_ };
      return display_name_;
    }

    // An inactive device has an empty source name. Never let an unresolved
    // ID turn into a request for the primary display.
    template<class Devices>
    bool
    resolve_device_id(std::string &id, const Devices &devices) const {
      const auto it = devices.find(id);
      if (it == devices.end()) return false;
      const auto &source = it->second.display_name;
      if (source.empty() || source != display_name()) return false;
      // A cloned source cannot be rotated independently via GDI.
      for (const auto &[other_id, device] : devices) {
        if (other_id != id && device.display_name == source) return false;
      }
      id = source;
      return true;
    }

  private:
    mutable std::mutex mutex_;
    std::string display_name_;
  };

  struct capture_session_t {
    std::string client_cert_uuid;
    bool running;
    bool control_only;
    std::shared_ptr<capture_target_t> target;
  };

  struct capture_target_result_t {
    bool found = false;
    std::shared_ptr<capture_target_t> target;
  };

  // First RUNNING video session authenticated by this certificate.
  inline capture_target_result_t
  select_current_capture(const std::vector<capture_session_t> &sessions, std::string_view client_cert_uuid) {
    if (client_cert_uuid.empty()) {
      return {};
    }
    for (const auto &session : sessions) {
      if (session.running && !session.control_only && session.client_cert_uuid == client_cert_uuid) {
        return { true, session.target };
      }
    }
    return {};
  }
}  // namespace streaming
