/**
 * @file src/platform/linux/away_mode.cpp
 * @brief Away mode on Linux — see away_mode.h.
 */
#include "away_mode.h"

// standard includes
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>

// lib includes
#include <unistd.h>

// local includes
#include "src/display_device/vdd_utils.h"
#include "src/logging.h"
#include "src/platform/linux/sdbus_session.h"

using namespace std::string_view_literals;

#if defined(SUNSHINE_HAVE_SDBUS)
  #include <systemd/sd-bus.h>
#endif

namespace platf::away_mode {
  namespace {
    /// Everything away mode holds; guarded because `/sleep` and `/resume` arrive on different
    /// threadpool threads.
    struct state_t {
      std::mutex mutex;
      int inhibitor_fd = -1;
      bool display_off = false;
    };

    state_t &
    state() {
      static state_t s;
      return s;
    }
  }  // namespace

  status_t
  enter(std::string &reason) {
    status_t result;

    auto &s = state();
    std::scoped_lock lock { s.mutex };

#if defined(SUNSHINE_HAVE_SDBUS)
    if (s.inhibitor_fd < 0) {
      sd_bus *bus = nullptr;
      if (sd_bus_open_system(&bus) >= 0) {
        sd_bus_message *reply = nullptr;
        const int rc = sd_bus_call_method(
          bus,
          "org.freedesktop.login1",
          "/org/freedesktop/login1",
          "org.freedesktop.login1.Manager",
          "Inhibit",
          nullptr,
          &reply,
          "ssss",
          "idle",
          "sunshine",
          "Away mode: Sunshine keeps the system awake while streaming",
          "block");

        if (rc >= 0) {
          int fd = -1;
          if (sd_bus_message_read(reply, "h", &fd) >= 0 && fd >= 0) {
            // Keep our own descriptor: sd-bus closes the one it handed out when the message goes.
            s.inhibitor_fd = ::dup(fd);
          }
          sd_bus_message_unref(reply);
        }
        else {
          BOOST_LOG(warning) << "logind refused the away-mode idle inhibitor: "sv << strerror(-rc);
        }
        sd_bus_unref(bus);
      }
      else {
        BOOST_LOG(warning) << "Away mode: no system bus, the system may still suspend"sv;
      }
    }
    result.inhibit_held = s.inhibitor_fd >= 0;
#endif

    const char *wayland_display = ::getenv("WAYLAND_DISPLAY");
    if (const auto command = display_power_command(false, wayland_display && *wayland_display)) {
      const auto run = display_device::vdd_utils::run_logged(*command);
      if (run.exit_code == 0) {
        s.display_off = true;
        result.display_off = true;
      }
      else {
        BOOST_LOG(warning) << "Away mode: `"sv << *command << "` failed: "sv << run.output;
      }
    }

    if (result.inhibit_held && result.display_off) {
      reason = "idle inhibitor held, display off";
    }
    else if (result.inhibit_held) {
      reason = "idle inhibitor held, display stays on (no DPMS helper for this session)";
    }
    else if (result.display_off) {
      reason = "display off, system sleep not inhibited";
    }
    else {
      reason = "nothing to do on this session";
    }
    return result;
  }

  void
  exit() {
    auto &s = state();
    std::scoped_lock lock { s.mutex };

    if (s.inhibitor_fd >= 0) {
      ::close(s.inhibitor_fd);
      s.inhibitor_fd = -1;
    }

    if (s.display_off) {
      const char *wayland_display = ::getenv("WAYLAND_DISPLAY");
      if (const auto command = display_power_command(true, wayland_display && *wayland_display)) {
        const auto run = display_device::vdd_utils::run_logged(*command);
        if (run.exit_code != 0) {
          BOOST_LOG(warning) << "Away mode: `"sv << *command << "` failed: "sv << run.output;
        }
      }
      s.display_off = false;
    }
  }

  bool
  active() {
    auto &s = state();
    std::scoped_lock lock { s.mutex };
    return s.inhibitor_fd >= 0 || s.display_off;
  }
}  // namespace platf::away_mode
