/**
 * @file tools/portal_session_probe.cpp
 * @brief Exercise the xdg-desktop-portal ScreenCast session lifecycle.
 *
 * The Wayland window-capture backend has to open a ScreenCast session before it
 * can ask for any stream. This probe proves that half of the protocol against
 * the running portal without showing a picker: it creates a session, waits for
 * the Request.Response signal, prints the session handle and closes the session
 * again. It is deliberately not part of the cmake build:
 *
 *     g++ -std=c++20 -O2 -I. tools/portal_session_probe.cpp -o /tmp/portal_session_probe -lsystemd
 *     /tmp/portal_session_probe
 *
 * Two things the future client must copy from here:
 *  - a{sv} entries are appended as one string: `sd_bus_message_append (m, "{sv}",
 *    key, "s", value)`. Appending "s" and then "v" separately fails with
 *    -ENXIO and silently leaves the dictionary empty, which makes the portal
 *    abort in xdp_session_initable_init() because it cannot find the token.
 *  - Request.Response is a **unicast** signal addressed to the caller's unique
 *    name, so it only arrives on the connection that made the call; a
 *    dbus-monitor/busctl monitor never sees it.
 */

#include <systemd/sd-bus.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "src/platform/linux/portal_paths.h"

namespace {

  struct response_t {
    bool received = false;
    unsigned code = 99;
    std::string session_handle;
  };

  std::string request_path;

  int
  on_response(sd_bus_message *message, void *userdata, sd_bus_error *) {
    auto *response = static_cast<response_t *>(userdata);
    const char *path = sd_bus_message_get_path(message);
    if (!path || request_path != path) {
      return 0;
    }

    response->received = true;

    unsigned code = 99;
    if (sd_bus_message_read(message, "u", &code) < 0) {
      return 0;
    }
    response->code = code;

    if (sd_bus_message_enter_container(message, 'a', "{sv}") < 0) {
      return 0;
    }
    if (sd_bus_message_enter_container(message, 'e', "sv") > 0) {
      const char *key = nullptr;
      sd_bus_message_read(message, "s", &key);
      if (key && std::strcmp(key, "session_handle") == 0) {
        const char *value = nullptr;
        if (sd_bus_message_enter_container(message, 'v', "s") > 0) {
          sd_bus_message_read(message, "s", &value);
          if (value) {
            response->session_handle = value;
          }
          sd_bus_message_exit_container(message);
        }
      }
      sd_bus_message_exit_container(message);
    }
    while (sd_bus_message_enter_container(message, 'e', "sv") > 0) {
      sd_bus_message_skip(message, "v");
      sd_bus_message_exit_container(message);
    }
    sd_bus_message_exit_container(message);

    return 0;
  }

}  // namespace

int
main() {
  sd_bus *bus = nullptr;
  if (sd_bus_open_user(&bus) < 0) {
    std::fprintf(stderr, "portal probe: cannot open the session bus\n");
    return 1;
  }

  response_t response;
  // A client has to know the Request path before it calls: the portal may answer before the
  // reply to CreateSession has been read, and Response is unicast, so a late subscription
  // misses it. Derive the path, subscribe to exactly that one, and check the portal agrees.
  const char *unique_name = nullptr;
  sd_bus_get_unique_name(bus, &unique_name);
  const auto predicted_request = platf::linux_portal::request_path(unique_name ? unique_name : "",
    "sunshine_portal_probe");
  if (predicted_request.empty()) {
    std::fprintf(stderr, "portal probe: cannot derive the Request path\n");
    sd_bus_unref(bus);
    return 1;
  }

  sd_bus_slot *slot = nullptr;
  const auto match = "type='signal',interface='org.freedesktop.portal.Request',member='Response',path='" +
                     predicted_request + "'";
  if (sd_bus_add_match(bus, &slot, match.c_str(), on_response, &response) < 0) {
    std::fprintf(stderr, "portal probe: cannot subscribe to Request.Response\n");
    sd_bus_unref(bus);
    return 1;
  }
  request_path = predicted_request;

  sd_bus_message *call = nullptr;
  if (sd_bus_message_new_method_call(bus, &call, "org.freedesktop.portal.Desktop",
        "/org/freedesktop/portal/desktop", "org.freedesktop.portal.ScreenCast",
        "CreateSession") < 0) {
    std::fprintf(stderr, "portal probe: cannot build the CreateSession call\n");
    sd_bus_slot_unref(slot);
    sd_bus_unref(bus);
    return 1;
  }

  int result = sd_bus_message_open_container(call, 'a', "{sv}");
  result = result < 0 ? result : sd_bus_message_append(call, "{sv}", "handle_token", "s", "sunshine_portal_probe");
  result = result < 0 ? result : sd_bus_message_append(call, "{sv}", "session_handle_token", "s", "sunshine_portal_probe_session");
  result = result < 0 ? result : sd_bus_message_close_container(call);
  if (result < 0) {
    std::fprintf(stderr, "portal probe: cannot marshal CreateSession options: %d\n", result);
    sd_bus_message_unref(call);
    sd_bus_slot_unref(slot);
    sd_bus_unref(bus);
    return 1;
  }

  sd_bus_error error = SD_BUS_ERROR_NULL;
  sd_bus_message *reply = nullptr;
  result = sd_bus_call(bus, call, 0, &error, &reply);
  if (result < 0) {
    std::fprintf(stderr, "portal probe: CreateSession not accepted: %d (%s)\n", result,
      error.message ? error.message : "no message");
    sd_bus_error_free(&error);
    sd_bus_message_unref(call);
    sd_bus_slot_unref(slot);
    sd_bus_unref(bus);
    return 1;
  }

  const char *path = nullptr;
  sd_bus_message_read(reply, "o", &path);
  const std::string returned_path = path ? path : "";
  const bool path_matches = returned_path == predicted_request;
  std::printf("request=%s predicted=%s matches=%s\n", returned_path.c_str(),
    predicted_request.c_str(), path_matches ? "yes" : "no");
  request_path = returned_path;
  sd_bus_message_unref(reply);
  if (!path_matches) {
    std::fprintf(stderr, "portal probe: the portal returned a different Request path\n");
    sd_bus_slot_unref(slot);
    sd_bus_unref(bus);
    return 1;
  }

  // The portal answers within milliseconds; the budget is for a backend that
  // has to be activated for the first time.
  for (int attempt = 0; attempt < 100 && !response.received; ++attempt) {
    sd_bus_process(bus, nullptr);
    if (response.received) {
      break;
    }
    sd_bus_wait(bus, 100000);
  }

  std::printf("response=%s code=%u session=%s\n", response.received ? "received" : "timeout",
    response.code, response.session_handle.c_str());

  int exit_code = response.received && response.code == 0 ? 0 : 1;
  if (exit_code == 0 && !response.session_handle.empty()) {
    sd_bus_error close_error = SD_BUS_ERROR_NULL;
    sd_bus_message *close_reply = nullptr;
    int closed = sd_bus_call_method(bus, "org.freedesktop.portal.Desktop",
      response.session_handle.c_str(), "org.freedesktop.portal.Session", "Close",
      &close_error, &close_reply, "");
    std::printf("close=%s\n", closed >= 0 ? "ok" : "failed");
    if (close_reply) {
      sd_bus_message_unref(close_reply);
    }
    sd_bus_error_free(&close_error);
  }

  sd_bus_message_unref(call);
  sd_bus_slot_unref(slot);
  sd_bus_unref(bus);
  return exit_code;
}
