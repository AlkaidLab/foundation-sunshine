/**
 * @file tests/portal/stub_portal.cpp
 * @brief Minimal stand-in for org.freedesktop.portal.ScreenCast used by the client test.
 *
 * The real portal shows a picker, needs a desktop session, and crashes when a client sends a
 * malformed call, none of which belongs in a test. This stub answers the interactive-free part
 * of the protocol (properties, CreateSession, SelectSources, Session.Close) with the same
 * request/response shape, so the client's bookkeeping can be exercised headlessly:
 *
 *     dbus-daemon --session --address=unix:path=$XDG_RUNTIME_DIR/bus --fork
 *     XDG_RUNTIME_DIR=$dir stub_portal &
 */

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <unistd.h>
#include <vector>

#include <systemd/sd-bus.h>

#include "src/platform/linux/portal_paths.h"

namespace {

  constexpr const char *k_object_path = "/org/freedesktop/portal/desktop";
  constexpr const char *k_screencast_interface = "org.freedesktop.portal.ScreenCast";
  constexpr const char *k_request_interface = "org.freedesktop.portal.Request";
  constexpr const char *k_session_interface = "org.freedesktop.portal.Session";

  // What the stub advertises. Matches what this machine's portal reports, so the test's
  // assertions are about the client, not about the stub's imagination.
  struct caps_t {
    std::uint32_t version { 6 };
    std::uint32_t source_types { 1 | 2 };  // monitor | window
    std::uint32_t cursor_modes { 1 | 2 | 4 };
  };

  struct stub_state {
    caps_t caps;
    std::vector<sd_bus_slot *> session_slots;
  };

  struct select_options_t {
    std::string restore_token;
    std::uint32_t persist_mode { 0 };
  };

  bool
  read_options(sd_bus_message *message, std::string *handle_token, std::string *session_token,
    select_options_t *select_options = nullptr) {
    if (sd_bus_message_enter_container(message, 'a', "{sv}") < 0) {
      return false;
    }

    while (sd_bus_message_enter_container(message, 'e', "sv") > 0) {
      const char *key = nullptr;
      if (sd_bus_message_read(message, "s", &key) < 0) {
        return false;
      }

      if (select_options && key && std::strcmp(key, "restore_token") == 0) {
        const char *value = nullptr;
        if (sd_bus_message_enter_container(message, 'v', "s") > 0) {
          if (sd_bus_message_read(message, "s", &value) >= 0 && value) {
            select_options->restore_token = value;
          }
          sd_bus_message_exit_container(message);
        }
      }
      else if (select_options && key && std::strcmp(key, "persist_mode") == 0) {
        std::uint32_t value = 0;
        if (sd_bus_message_enter_container(message, 'v', "u") > 0) {
          if (sd_bus_message_read(message, "u", &value) >= 0) {
            select_options->persist_mode = value;
          }
          sd_bus_message_exit_container(message);
        }
      }
      else if (key && (std::strcmp(key, "handle_token") == 0 || std::strcmp(key, "session_handle_token") == 0)) {
        const char *value = nullptr;
        if (sd_bus_message_enter_container(message, 'v', "s") > 0) {
          if (sd_bus_message_read(message, "s", &value) >= 0 && value) {
            if (std::strcmp(key, "handle_token") == 0) {
              *handle_token = value;
            }
            else {
              *session_token = value;
            }
          }
          sd_bus_message_exit_container(message);
        }
      }
      else {
        sd_bus_message_skip(message, "v");
      }

      sd_bus_message_exit_container(message);
    }

    return sd_bus_message_exit_container(message) >= 0;
  }

  int
  emit_response(sd_bus *bus, const std::string &request_path, const std::string &session_handle) {
    if (session_handle.empty()) {
      return sd_bus_emit_signal(bus, request_path.c_str(), k_request_interface, "Response",
        "ua{sv}", static_cast<unsigned>(0), static_cast<unsigned>(0));
    }

    return sd_bus_emit_signal(bus, request_path.c_str(), k_request_interface, "Response",
      "ua{sv}", static_cast<unsigned>(0), 1u, "session_handle", "s", session_handle.c_str());
  }

  // The restore token echoes the one the client passed to SelectSources, so a test can prove the
  // option round-trips; the fallback lets a first session (no token) still observe one.
  std::string g_restore_token = "stub-restore-token";

  // Start answers with `streams`, a(ua{sv}) and `restore_token`, s; one synthetic stream is enough.
  int
  emit_start_response(sd_bus *bus, const std::string &request_path, const std::string &restore_token) {
    sd_bus_message *message = nullptr;
    int result = sd_bus_message_new_signal(bus, &message, request_path.c_str(), k_request_interface, "Response");
    if (result < 0) {
      return result;
    }

    result = sd_bus_message_append(message, "u", static_cast<unsigned>(0));
    if (result >= 0) {
      result = sd_bus_message_open_container(message, 'a', "{sv}");
    }
    if (result >= 0) {
      result = sd_bus_message_open_container(message, 'e', "sv");
    }
    if (result >= 0) {
      result = sd_bus_message_append(message, "s", "streams");
    }
    if (result >= 0) {
      result = sd_bus_message_open_container(message, 'v', "a(ua{sv})");
    }
    if (result >= 0) {
      result = sd_bus_message_open_container(message, 'a', "(ua{sv})");
    }
    if (result >= 0) {
      result = sd_bus_message_open_container(message, 'r', "ua{sv}");
    }
    if (result >= 0) {
      result = sd_bus_message_append(message, "u", static_cast<std::uint32_t>(42));
    }
    if (result >= 0) {
      result = sd_bus_message_open_container(message, 'a', "{sv}");
    }
    if (result >= 0) {
      result = sd_bus_message_append(message, "{sv}", "size", "(ii)", 1920, 1080);
    }
    if (result >= 0) {
      result = sd_bus_message_append(message, "{sv}", "source_type", "u", static_cast<std::uint32_t>(1));
    }
    if (result >= 0) {
      result = sd_bus_message_close_container(message);
    }
    if (result >= 0) {
      result = sd_bus_message_close_container(message);
    }
    if (result >= 0) {
      result = sd_bus_message_close_container(message);
    }
    if (result >= 0) {
      result = sd_bus_message_close_container(message);
    }
    if (result >= 0) {
      result = sd_bus_message_close_container(message);
    }
    if (result >= 0) {
      result = sd_bus_message_append(message, "{sv}", "restore_token", "s", restore_token.c_str());
    }
    if (result >= 0) {
      result = sd_bus_message_close_container(message);
    }
    if (result < 0) {
      sd_bus_message_unref(message);
      return result;
    }

    result = sd_bus_send(bus, message, nullptr);
    sd_bus_message_unref(message);
    return result;
  }

  // OpenPipeWireRemote answers with a single fd named `fd`; a pipe's read end is enough.
  int
  emit_fd_response(sd_bus *bus, const std::string &request_path) {
    int pipe_fds[2] = { -1, -1 };
    if (pipe2(pipe_fds, O_CLOEXEC) < 0) {
      return -errno;
    }

    // A byte already in the pipe lets the client prove the descriptor it got is the same one.
    const char marker = 'x';
    if (write(pipe_fds[1], &marker, 1) != 1) {
      close(pipe_fds[0]);
      close(pipe_fds[1]);
      return -errno;
    }

    sd_bus_message *message = nullptr;
    int result = sd_bus_message_new_signal(bus, &message, request_path.c_str(), k_request_interface, "Response");
    if (result >= 0) {
      result = sd_bus_message_append(message, "u", static_cast<unsigned>(0));
    }
    if (result >= 0) {
      result = sd_bus_message_open_container(message, 'a', "{sv}");
    }
    if (result >= 0) {
      result = sd_bus_message_open_container(message, 'e', "sv");
    }
    if (result >= 0) {
      result = sd_bus_message_append(message, "s", "fd");
    }
    if (result >= 0) {
      result = sd_bus_message_append(message, "v", "h", pipe_fds[0]);
    }
    if (result >= 0) {
      result = sd_bus_message_close_container(message);
    }
    if (result >= 0) {
      result = sd_bus_message_close_container(message);
    }
    if (result < 0) {
      sd_bus_message_unref(message);
      close(pipe_fds[0]);
      close(pipe_fds[1]);
      return result;
    }

    result = sd_bus_send(bus, message, nullptr);
    sd_bus_message_unref(message);
    close(pipe_fds[0]);
    close(pipe_fds[1]);

    // The client keeps the write end: writing a byte proves the descriptor crossed the bus alive.
    return result;
  }

  int
  on_session_close(sd_bus_message *message, void *, sd_bus_error *) {
    std::printf("stub: Session.Close %s\n", sd_bus_message_get_path(message));
    std::fflush(stdout);
    return sd_bus_reply_method_return(message, "");
  }

  const sd_bus_vtable session_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Close", "", "", on_session_close, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END
  };

  int
  on_create_session(sd_bus_message *message, void *userdata, sd_bus_error *error) {
    auto *state = static_cast<stub_state *>(userdata);

    std::string handle_token;
    std::string session_token;
    if (!read_options(message, &handle_token, &session_token)) {
      return sd_bus_error_setf(error, SD_BUS_ERROR_INVALID_ARGS, "options are not an a{sv}");
    }
    if (handle_token.empty() || session_token.empty()) {
      return sd_bus_error_setf(error, SD_BUS_ERROR_INVALID_ARGS, "missing tokens");
    }

    const char *sender = sd_bus_message_get_sender(message);
    const auto request_path = platf::linux_portal::request_path(sender ? sender : "", handle_token);
    const auto session_path = platf::linux_portal::session_path(sender ? sender : "", session_token);
    if (request_path.empty() || session_path.empty()) {
      return sd_bus_error_setf(error, SD_BUS_ERROR_INVALID_ARGS, "tokens cannot form a path");
    }

    sd_bus_slot *slot = nullptr;
    const int added = sd_bus_add_object_vtable(sd_bus_message_get_bus(message), &slot,
      session_path.c_str(), k_session_interface, session_vtable, nullptr);
    if (added < 0) {
      return added;
    }
    state->session_slots.push_back(slot);

    std::printf("stub: CreateSession request=%s session=%s\n", request_path.c_str(), session_path.c_str());
    std::fflush(stdout);

    const int replied = sd_bus_reply_method_return(message, "o", request_path.c_str());
    if (replied < 0) {
      return replied;
    }

    return emit_response(sd_bus_message_get_bus(message), request_path, session_path);
  }

  int
  on_select_sources(sd_bus_message *message, void *, sd_bus_error *error) {
    const char *session = nullptr;
    if (sd_bus_message_read(message, "o", &session) < 0) {
      return sd_bus_error_setf(error, SD_BUS_ERROR_INVALID_ARGS, "no session handle");
    }

    std::string handle_token;
    std::string unused_session_token;
    select_options_t select_options;
    if (!read_options(message, &handle_token, &unused_session_token, &select_options)) {
      return sd_bus_error_setf(error, SD_BUS_ERROR_INVALID_ARGS, "options are not an a{sv}");
    }

    const char *sender = sd_bus_message_get_sender(message);
    const auto request_path = platf::linux_portal::request_path(sender ? sender : "", handle_token);
    if (request_path.empty()) {
      return sd_bus_error_setf(error, SD_BUS_ERROR_INVALID_ARGS, "no handle token");
    }

    if (!select_options.restore_token.empty()) {
      g_restore_token = select_options.restore_token;
    }

    std::printf("stub: SelectSources session=%s request=%s persist_mode=%u restore_token=%s\n",
      session ? session : "(null)", request_path.c_str(), select_options.persist_mode,
      select_options.restore_token.empty() ? "(none)" : select_options.restore_token.c_str());
    std::fflush(stdout);

    const int replied = sd_bus_reply_method_return(message, "o", request_path.c_str());
    if (replied < 0) {
      return replied;
    }

    // STUB_PORTAL_REJECT_TOKEN models a portal that forgot the token (restarted, revoked): the
    // request fails with code 2 and the client is expected to retry without it.
    if (!select_options.restore_token.empty() && std::getenv("STUB_PORTAL_REJECT_TOKEN")) {
      return sd_bus_emit_signal(sd_bus_message_get_bus(message), request_path.c_str(),
        k_request_interface, "Response", "ua{sv}", static_cast<unsigned>(2), static_cast<unsigned>(0));
    }

    return emit_response(sd_bus_message_get_bus(message), request_path, {});
  }

  int
  on_start(sd_bus_message *message, void *, sd_bus_error *error) {
    const char *session = nullptr;
    if (sd_bus_message_read(message, "o", &session) < 0) {
      return sd_bus_error_setf(error, SD_BUS_ERROR_INVALID_ARGS, "no session handle");
    }

    std::string handle_token;
    std::string unused_session_token;
    if (!read_options(message, &handle_token, &unused_session_token)) {
      return sd_bus_error_setf(error, SD_BUS_ERROR_INVALID_ARGS, "options are not an a{sv}");
    }

    const char *sender = sd_bus_message_get_sender(message);
    const auto request_path = platf::linux_portal::request_path(sender ? sender : "", handle_token);
    if (request_path.empty()) {
      return sd_bus_error_setf(error, SD_BUS_ERROR_INVALID_ARGS, "no handle token");
    }

    std::printf("stub: Start session=%s request=%s\n", session ? session : "(null)", request_path.c_str());
    std::fflush(stdout);

    const int replied = sd_bus_reply_method_return(message, "o", request_path.c_str());
    if (replied < 0) {
      return replied;
    }

    const int emitted = emit_start_response(sd_bus_message_get_bus(message), request_path, g_restore_token);
    if (emitted >= 0 && std::getenv("STUB_PORTAL_CLOSE_AFTER_START")) {
      // What a revoked source or a closed window looks like: the session dies right after Start.
      return sd_bus_emit_signal(sd_bus_message_get_bus(message), session, k_session_interface, "Closed", "");
    }
    return emitted;
  }

  int
  on_open_pipewire_remote(sd_bus_message *message, void *, sd_bus_error *error) {
    const char *session = nullptr;
    if (sd_bus_message_read(message, "o", &session) < 0) {
      return sd_bus_error_setf(error, SD_BUS_ERROR_INVALID_ARGS, "no session handle");
    }

    std::string handle_token;
    std::string unused_session_token;
    if (!read_options(message, &handle_token, &unused_session_token)) {
      return sd_bus_error_setf(error, SD_BUS_ERROR_INVALID_ARGS, "options are not an a{sv}");
    }

    const char *sender = sd_bus_message_get_sender(message);
    const auto request_path = platf::linux_portal::request_path(sender ? sender : "", handle_token);
    if (request_path.empty()) {
      return sd_bus_error_setf(error, SD_BUS_ERROR_INVALID_ARGS, "no handle token");
    }

    std::printf("stub: OpenPipeWireRemote session=%s request=%s\n", session ? session : "(null)",
      request_path.c_str());
    std::fflush(stdout);

    const int replied = sd_bus_reply_method_return(message, "o", request_path.c_str());
    if (replied < 0) {
      return replied;
    }

    return emit_fd_response(sd_bus_message_get_bus(message), request_path);
  }

  const sd_bus_vtable screencast_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_PROPERTY("version", "u", nullptr, offsetof(caps_t, version), SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("AvailableSourceTypes", "u", nullptr, offsetof(caps_t, source_types), SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("AvailableCursorModes", "u", nullptr, offsetof(caps_t, cursor_modes), SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_METHOD("CreateSession", "a{sv}", "o", on_create_session, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SelectSources", "oa{sv}", "o", on_select_sources, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Start", "oa{sv}", "o", on_start, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("OpenPipeWireRemote", "oa{sv}", "o", on_open_pipewire_remote, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END
  };

}  // namespace

int
main() {
  sd_bus *bus = nullptr;
  if (sd_bus_open_user(&bus) < 0) {
    std::fprintf(stderr, "stub: cannot open the session bus\n");
    return 1;
  }

  stub_state state;
  if (sd_bus_add_object_vtable(bus, nullptr, k_object_path, k_screencast_interface,
        screencast_vtable, &state) < 0) {
    std::fprintf(stderr, "stub: cannot export the ScreenCast object\n");
    return 1;
  }
  const int owned = sd_bus_request_name(bus, "org.freedesktop.portal.Desktop", 0);
  if (owned < 0) {
    std::fprintf(stderr, "stub: cannot own org.freedesktop.portal.Desktop: %d (%s)\n", owned, std::strerror(-owned));
    return 1;
  }

  std::printf("stub: ready version=%u sources=%u cursors=%u\n", state.caps.version,
    state.caps.source_types, state.caps.cursor_modes);
  std::fflush(stdout);

  for (;;) {
    const int processed = sd_bus_process(bus, nullptr);
    if (processed < 0) {
      std::fprintf(stderr, "stub: process failed: %d\n", processed);
      return 1;
    }
    if (processed > 0) {
      continue;
    }
    sd_bus_wait(bus, 100000);
  }
}
