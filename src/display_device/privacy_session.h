#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>

#include "physical_screen_mode.h"

namespace display_device {
  // Accessed under the display session mutex. Tickets and media sessions share the
  // validity flag, including during handoff; their destructors may run on any thread.
  class privacy_session_t {
  public:
    using lease_t = std::shared_ptr<std::atomic_bool>;

    template<class Released>
    lease_t
    begin(physical_screen_mode_e mode, Released released) {
      const auto generation = ++generation_;
      auto lease = lease_t(new std::atomic_bool(true), [generation, released = std::move(released)](auto *valid) {
        delete valid;
        released(generation);
      });
      current_ = lease;
      configured_ = true;
      mode_ = mode;
      return lease;
    }

    lease_t acquire() const { return current_.lock(); }
    bool configured() const { return configured_; }
    physical_screen_mode_e mode() const { return mode_; }
    bool allows(physical_screen_mode_e request) const {
      return configured_ && (request == physical_screen_mode_e::follow_host || request == mode_);
    }
    std::uint64_t generation() const { return generation_; }
    bool owns(std::uint64_t generation) const { return configured_ && generation == generation_; }

    void
    revoke() {
      if (auto lease = acquire()) lease->store(false);
      configured_ = false;
      current_.reset();
    }

  private:
    std::weak_ptr<std::atomic_bool> current_;
    std::uint64_t generation_ {};
    bool configured_ {};
    physical_screen_mode_e mode_ { physical_screen_mode_e::follow_host };
  };
}  // namespace display_device
