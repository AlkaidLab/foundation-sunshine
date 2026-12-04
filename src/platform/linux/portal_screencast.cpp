/**
 * @file src/platform/linux/portal_screencast.cpp
 * @brief Client half of the portal's ScreenCast interface (see the header for the contract).
 */
#include "src/platform/linux/portal_screencast.h"

#include <atomic>
#include <chrono>
#include <fcntl.h>
#include <functional>
#include <string>
#include <vector>

#include "src/platform/linux/portal_paths.h"
#include "src/platform/linux/sdbus_session.h"

#if defined(SUNSHINE_HAVE_SDBUS)

  #include <systemd/sd-bus.h>

namespace platf::linux_portal {

  namespace {
    constexpr const char *k_portal_name = "org.freedesktop.portal.Desktop";
    constexpr const char *k_portal_path = "/org/freedesktop/portal/desktop";
    constexpr const char *k_screencast_interface = "org.freedesktop.portal.ScreenCast";
    constexpr const char *k_session_interface = "org.freedesktop.portal.Session";

    // The portal answers in milliseconds; the budget absorbs a backend that has to be started.
    constexpr auto k_response_timeout = std::chrono::seconds { 10 };

    struct response_t {
      std::string path;
      bool received { false };
      unsigned code { 2 };  // 2 == cancelled per the portal spec
      std::string session_handle;
      std::vector<stream_info_t> streams;
      std::string restore_token;
      int fd { -1 };
    };

    // sd-bus hands the received descriptor over to the message; the response object outlives the
    // message, so the fd has to be dup'ed (and closed) by us.
    int
    dup_fd(int fd) {
      if (fd < 0) {
        return -1;
      }
      const int copy = fcntl(fd, F_DUPFD_CLOEXEC, 3);
      return copy >= 0 ? copy : -1;
    }

    void
    read_streams(sd_bus_message *message, std::vector<stream_info_t> *streams) {
      if (sd_bus_message_enter_container(message, 'a', "(ua{sv})") < 0) {
        return;
      }

      while (sd_bus_message_enter_container(message, 'r', "ua{sv}") > 0) {
        stream_info_t stream;
        if (sd_bus_message_read(message, "u", &stream.pipewire_node) < 0) {
          break;
        }

        if (sd_bus_message_enter_container(message, 'a', "{sv}") < 0) {
          break;
        }
        while (sd_bus_message_enter_container(message, 'e', "sv") > 0) {
          const char *key = nullptr;
          if (sd_bus_message_read(message, "s", &key) < 0) {
            break;
          }

          if (key && std::string_view { key } == "size") {
            if (sd_bus_message_enter_container(message, 'v', "(ii)") > 0) {
              sd_bus_message_read(message, "(ii)", &stream.width, &stream.height);
              sd_bus_message_exit_container(message);
            }
          }
          else if (key && std::string_view { key } == "source_type") {
            if (sd_bus_message_enter_container(message, 'v', "u") > 0) {
              sd_bus_message_read(message, "u", &stream.source_type);
              sd_bus_message_exit_container(message);
            }
          }
          else {
            sd_bus_message_skip(message, "v");
          }

          sd_bus_message_exit_container(message);
        }
        sd_bus_message_exit_container(message);
        sd_bus_message_exit_container(message);

        streams->push_back(stream);
      }

      sd_bus_message_exit_container(message);
    }

    int
    on_response(sd_bus_message *message, void *userdata, sd_bus_error *) {
      auto *response = static_cast<response_t *>(userdata);
      const char *path = sd_bus_message_get_path(message);
      if (!path || response->path != path) {
        return 0;
      }

      response->received = true;

      unsigned code = 2;
      if (sd_bus_message_read(message, "u", &code) < 0) {
        return 0;
      }
      response->code = code;

      if (sd_bus_message_enter_container(message, 'a', "{sv}") < 0) {
        return 0;
      }
      while (sd_bus_message_enter_container(message, 'e', "sv") > 0) {
        const char *key = nullptr;
        if (sd_bus_message_read(message, "s", &key) < 0) {
          break;
        }

        if (key && std::string_view { key } == "session_handle") {
          const char *value = nullptr;
          if (sd_bus_message_enter_container(message, 'v', "s") > 0) {
            if (sd_bus_message_read(message, "s", &value) >= 0 && value) {
              response->session_handle = value;
            }
            sd_bus_message_exit_container(message);
          }
        }
        else if (key && std::string_view { key } == "streams") {
          if (sd_bus_message_enter_container(message, 'v', "a(ua{sv})") > 0) {
            read_streams(message, &response->streams);
            sd_bus_message_exit_container(message);
          }
        }
        else if (key && std::string_view { key } == "restore_token") {
          const char *value = nullptr;
          if (sd_bus_message_enter_container(message, 'v', "s") > 0) {
            if (sd_bus_message_read(message, "s", &value) >= 0 && value) {
              response->restore_token = value;
            }
            sd_bus_message_exit_container(message);
          }
        }
        else if (key && std::string_view { key } == "fd") {
          int fd = -1;
          if (sd_bus_message_enter_container(message, 'v', "h") > 0) {
            if (sd_bus_message_read(message, "h", &fd) >= 0) {
              response->fd = dup_fd(fd);
            }
            sd_bus_message_exit_container(message);
          }
        }
        else {
          sd_bus_message_skip(message, "v");
        }

        sd_bus_message_exit_container(message);
      }
      sd_bus_message_exit_container(message);

      return 0;
    }

    std::string
    make_token(const char *prefix, unsigned number) {
      return std::string { prefix } + std::to_string(number);
    }

    int
    append_token(sd_bus_message *message, const char *key, const std::string &value) {
      return sd_bus_message_append(message, "{sv}", key, "s", value.c_str());
    }

    int
    append_u32(sd_bus_message *message, const char *key, std::uint32_t value) {
      return sd_bus_message_append(message, "{sv}", key, "u", value);
    }

    int
    append_bool(sd_bus_message *message, const char *key, bool value) {
      return sd_bus_message_append(message, "{sv}", key, "b", static_cast<int>(value));
    }

    bool
    name_has_owner(sd_bus *bus, const char *name) {
      sd_bus_error bus_error = SD_BUS_ERROR_NULL;
      sd_bus_message *reply = nullptr;
      int present = 0;
      int result = sd_bus_call_method(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
        "org.freedesktop.DBus", "NameHasOwner", &bus_error, &reply, "s", name);
      if (result >= 0) {
        result = sd_bus_message_read(reply, "b", &present);
      }
      sd_bus_error_free(&bus_error);
      if (reply) {
        sd_bus_message_unref(reply);
      }
      return result >= 0 && present != 0;
    }

    void
    set_error(std::string *error, const std::string &text) {
      if (error) {
        *error = text;
      }
    }
  }  // namespace

  struct screencast_t::impl_t {
    sd_bus *bus { nullptr };
    std::string sender;
    std::string session_handle;
    unsigned call_number { 0 };
    sd_bus_slot *closed_slot { nullptr };
    std::atomic<bool> closed { false };

    ~impl_t() {
      if (closed_slot) {
        sd_bus_slot_unref(closed_slot);
      }
      if (bus) {
        sd_bus_unref(bus);
      }
    }

    // The portal signals an ended session (source revoked, window closed, portal restarted) with
    // Session.Closed; the capture loop polls session_closed() and ends the stream on it.
    static int
    on_session_closed(sd_bus_message *, void *userdata, sd_bus_error *) {
      static_cast<impl_t *>(userdata)->closed.store(true);
      return 1;
    }

    /**
     * @brief Call one ScreenCast method and wait for its Response.
     * @param prefix Appends the arguments that precede the options dictionary (e.g. the session
     *               handle of SelectSources); may be empty.
     * @param options Appends the method-specific dictionary entries; `handle_token` is already
     *                present.
     * @param response Returns the reply's code and result dictionary.
     */
    bool
    call(const char *method, const std::function<int(sd_bus_message *)> &prefix,
      const std::function<int(sd_bus_message *)> &options, response_t *response, std::string *error) {
      const auto handle_token = make_token("sunshine_call", ++call_number);
      response->path = request_path(sender, handle_token);
      if (response->path.empty()) {
        set_error(error, "cannot derive the portal Request path for " + sender);
        return false;
      }

      sd_bus_slot *slot = nullptr;
      const auto match = "type='signal',interface='org.freedesktop.portal.Request',member='Response',path='" +
                         response->path + "'";
      if (sd_bus_add_match(bus, &slot, match.c_str(), on_response, response) < 0) {
        set_error(error, "cannot subscribe to the portal Response signal");
        return false;
      }

      sd_bus_message *message = nullptr;
      int result = sd_bus_message_new_method_call(bus, &message, k_portal_name, k_portal_path,
        k_screencast_interface, method);
      if (result >= 0 && prefix) {
        result = prefix(message);
      }
      if (result >= 0) {
        result = sd_bus_message_open_container(message, 'a', "{sv}");
      }
      if (result >= 0) {
        result = append_token(message, "handle_token", handle_token);
      }
      if (result >= 0) {
        result = options(message);
      }
      if (result >= 0) {
        result = sd_bus_message_close_container(message);
      }
      if (result < 0) {
        set_error(error, std::string { "cannot marshal the " } + method + " options: " + std::to_string(result));
        sd_bus_message_unref(message);
        sd_bus_slot_unref(slot);
        return false;
      }

      sd_bus_error call_error = SD_BUS_ERROR_NULL;
      sd_bus_message *reply = nullptr;
      result = sd_bus_call(bus, message, 0, &call_error, &reply);
      sd_bus_message_unref(message);
      if (result < 0) {
        set_error(error, std::string { method } + " rejected: " +
                           (call_error.message ? call_error.message : "no error message"));
        sd_bus_error_free(&call_error);
        sd_bus_slot_unref(slot);
        return false;
      }
      sd_bus_message_unref(reply);

      const auto deadline = std::chrono::steady_clock::now() + k_response_timeout;
      while (!response->received && std::chrono::steady_clock::now() < deadline) {
        sd_bus_process(bus, nullptr);
        if (response->received) {
          break;
        }
        sd_bus_wait(bus, 100000);
      }

      sd_bus_slot_unref(slot);

      if (!response->received) {
        set_error(error, std::string { "the portal did not answer " } + method + " in time");
        return false;
      }

      if (response->code != 0) {
        set_error(error, std::string { method } + " was not accepted by the portal (code " +
                           std::to_string(response->code) + ")");
        return false;
      }

      return true;
    }
  };

  screencast_t::screencast_t():
      impl { std::make_unique<impl_t>() } {}

  screencast_t::~screencast_t() {
    close();
  }

  std::unique_ptr<screencast_t>
  screencast_t::open(std::string *error) {
    std::unique_ptr<screencast_t> client { new screencast_t {} };

    client->impl->bus = platf::sdbus::open_user_bus();
    if (!client->impl->bus) {
      set_error(error, "no session bus (XDG_RUNTIME_DIR unset or libsystemd missing)");
      return nullptr;
    }

    const char *unique_name = nullptr;
    if (sd_bus_get_unique_name(client->impl->bus, &unique_name) < 0 || !unique_name) {
      set_error(error, "the session bus did not assign a unique name");
      return nullptr;
    }

    client->impl->sender = unique_name;
    if (escaped_sender(client->impl->sender).empty()) {
      set_error(error, "unexpected bus unique name " + client->impl->sender);
      return nullptr;
    }

    // Make sure the portal is actually there before pretending to be a client.
    if (!name_has_owner(client->impl->bus, k_portal_name)) {
      set_error(error, std::string { k_portal_name } + " is not running");
      return nullptr;
    }

    return client;
  }

  std::optional<screencast_caps_t>
  screencast_t::capabilities(std::string *error) {
    screencast_caps_t caps;

    const auto read_property = [this, error](const char *name, std::uint32_t *out) {
      sd_bus_error bus_error = SD_BUS_ERROR_NULL;
      std::uint32_t value = 0;
      const int result = sd_bus_get_property_trivial(impl->bus, k_portal_name, k_portal_path,
        k_screencast_interface, name, &bus_error, 'u', &value);
      if (result < 0) {
        set_error(error, std::string { "cannot read ScreenCast." } + name + ": " +
                           (bus_error.message ? bus_error.message : std::to_string(result)));
        sd_bus_error_free(&bus_error);
        return false;
      }
      sd_bus_error_free(&bus_error);
      *out = value;
      return true;
    };

    if (!read_property("version", &caps.version) ||
        !read_property("AvailableSourceTypes", &caps.source_types) ||
        !read_property("AvailableCursorModes", &caps.cursor_modes)) {
      return std::nullopt;
    }

    return caps;
  }

  bool
  screencast_t::create_session(std::string *error) {
    if (!impl->session_handle.empty()) {
      close();
    }

    const auto session_token = make_token("sunshine_session", impl->call_number + 1);
    response_t response;
    const auto options = [&session_token](sd_bus_message *message) {
      return append_token(message, "session_handle_token", session_token);
    };

    if (!impl->call("CreateSession", {}, options, &response, error)) {
      return false;
    }

    if (response.session_handle.empty()) {
      set_error(error, "the portal created a session but returned no handle");
      return false;
    }

    impl->session_handle = response.session_handle;
    impl->closed.store(false);

    // Subscribe now: the session dies after Start (revoked source, closed window, portal exit) and
    // that is exactly when this has to fire.
    const std::string match = std::string { "type='signal',sender=" } + k_portal_name +
                              ",path='" + impl->session_handle + "',interface=" + k_session_interface +
                              ",member='Closed'";
    if (sd_bus_add_match(impl->bus, &impl->closed_slot, match.c_str(), impl_t::on_session_closed, impl.get()) < 0) {
      // Losing the watch only costs us the early end of a dead stream; the session still works.
      impl->closed_slot = nullptr;
    }
    return true;
  }

  bool
  screencast_t::session_closed() {
    if (!impl || !impl->bus) {
      return false;
    }
    while (sd_bus_process(impl->bus, nullptr) > 0) {
    }
    return impl->closed.load();
  }

  bool
  screencast_t::select_sources(std::uint32_t types, std::uint32_t cursor_modes, bool multiple,
    const std::string &restore_token, std::uint32_t persist_mode, std::string *error) {
    if (impl->session_handle.empty()) {
      set_error(error, "select_sources called without a session");
      return false;
    }

    response_t response;
    const auto prefix = [this](sd_bus_message *message) {
      return sd_bus_message_append(message, "o", impl->session_handle.c_str());
    };
    const auto options = [types, cursor_modes, multiple, &restore_token, persist_mode](sd_bus_message *message) {
      int result = append_u32(message, "types", types);
      if (result >= 0) {
        result = append_u32(message, "cursor_mode", cursor_modes);
      }
      if (result >= 0) {
        result = append_bool(message, "multiple", multiple);
      }
      if (result >= 0 && persist_mode != 0) {
        result = append_u32(message, "persist_mode", persist_mode);
      }
      if (result >= 0 && !restore_token.empty()) {
        result = append_token(message, "restore_token", restore_token);
      }
      return result;
    };

    return impl->call("SelectSources", prefix, options, &response, error);
  }

  std::optional<start_result_t>
  screencast_t::start(std::string *error) {
    if (impl->session_handle.empty()) {
      set_error(error, "start called without a session");
      return std::nullopt;
    }

    response_t response;
    const auto prefix = [this](sd_bus_message *message) {
      return sd_bus_message_append(message, "o", impl->session_handle.c_str());
    };
    const auto options = [](sd_bus_message *) { return 0; };

    if (!impl->call("Start", prefix, options, &response, error)) {
      return std::nullopt;
    }

    if (response.streams.empty()) {
      set_error(error, "the portal started the stream but returned no PipeWire node");
      return std::nullopt;
    }

    start_result_t result;
    result.streams = std::move(response.streams);
    result.restore_token = std::move(response.restore_token);
    return result;
  }

  std::optional<start_result_t>
  screencast_t::start_session(std::uint32_t types, std::uint32_t cursor_modes, bool multiple,
    const std::string &restore_token, std::uint32_t persist_mode, std::string *used_token,
    std::string *error) {
    if (used_token) {
      used_token->clear();
    }

    const auto attempt = [&](const std::string &token) -> std::optional<start_result_t> {
      if (!create_session(error)) {
        return std::nullopt;
      }
      if (!select_sources(types, cursor_modes, multiple, token, persist_mode, error)) {
        return std::nullopt;
      }
      return start(error);
    };

    auto started = attempt(restore_token);
    if (started || restore_token.empty()) {
      if (started && used_token) {
        *used_token = restore_token;
      }
      return started;
    }

    // The stored token is stale. Drop the half-built session, ask again without a token and let
    // the caller forget the token it handed us.
    close();
    started = attempt({});
    if (started && used_token) {
      used_token->clear();
    }
    return started;
  }

  int
  screencast_t::open_pipewire_remote(std::string *error) {
    if (impl->session_handle.empty()) {
      set_error(error, "open_pipewire_remote called without a session");
      return -1;
    }

    response_t response;
    const auto prefix = [this](sd_bus_message *message) {
      return sd_bus_message_append(message, "o", impl->session_handle.c_str());
    };
    const auto options = [](sd_bus_message *) { return 0; };

    if (!impl->call("OpenPipeWireRemote", prefix, options, &response, error)) {
      return -1;
    }

    if (response.fd < 0) {
      set_error(error, "the portal answered OpenPipeWireRemote without a descriptor");
      return -1;
    }

    return response.fd;
  }

  const std::string &
  screencast_t::session_handle() const {
    return impl->session_handle;
  }

  void
  screencast_t::close() {
    if (!impl || impl->session_handle.empty() || !impl->bus) {
      return;
    }

    sd_bus_error bus_error = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = nullptr;
    sd_bus_call_method(impl->bus, k_portal_name, impl->session_handle.c_str(), k_session_interface,
      "Close", &bus_error, &reply, "");
    sd_bus_error_free(&bus_error);
    if (reply) {
      sd_bus_message_unref(reply);
    }

    if (impl->closed_slot) {
      sd_bus_slot_unref(impl->closed_slot);
      impl->closed_slot = nullptr;
    }
    impl->session_handle.clear();
  }

}  // namespace platf::linux_portal

#else  // SUNSHINE_HAVE_SDBUS

namespace platf::linux_portal {
  struct screencast_t::impl_t {};

  screencast_t::screencast_t() = default;
  screencast_t::~screencast_t() = default;

  std::unique_ptr<screencast_t>
  screencast_t::open(std::string *error) {
    if (error) {
      *error = "built without libsystemd";
    }
    return nullptr;
  }

  std::optional<screencast_caps_t>
  screencast_t::capabilities(std::string *error) {
    if (error) {
      *error = "built without libsystemd";
    }
    return std::nullopt;
  }

  bool
  screencast_t::create_session(std::string *error) {
    if (error) {
      *error = "built without libsystemd";
    }
    return false;
  }

  bool
  screencast_t::select_sources(std::uint32_t, std::uint32_t, bool, const std::string &, std::uint32_t, std::string *error) {
    if (error) {
      *error = "built without libsystemd";
    }
    return false;
  }

  std::optional<start_result_t>
  screencast_t::start(std::string *error) {
    if (error) {
      *error = "built without libsystemd";
    }
    return std::nullopt;
  }

  int
  screencast_t::open_pipewire_remote(std::string *error) {
    if (error) {
      *error = "built without libsystemd";
    }
    return -1;
  }

  const std::string &
  screencast_t::session_handle() const {
    static const std::string empty;
    return empty;
  }

  void
  bool
  screencast_t::session_closed() {
    return false;
  }

  screencast_t::close() {}
}  // namespace platf::linux_portal

#endif  // SUNSHINE_HAVE_SDBUS
