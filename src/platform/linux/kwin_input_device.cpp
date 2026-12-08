#include "src/platform/linux/kwin_input_device.h"

#include "src/logging.h"
#include "src/platform/linux/sdbus_session.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

using namespace std::string_view_literals;

namespace platf::kwin_input {

  namespace {
    /// Read a /sys attribute, dropping the trailing newline. Empty on failure.
    std::string
    read_attr(const std::filesystem::path &path) {
      std::ifstream file { path };
      if (!file) {
        return {};
      }
      std::string value;
      std::getline(file, value);
      while (!value.empty() && (value.back() == '\r' || value.back() == '\n' || value.back() == ' ')) {
        value.pop_back();
      }
      return value;
    }

    /// "card1-DP-2" -> "DP-2". Anything without a dash is returned unchanged.
    std::string
    connector_from_entry(const std::string &entry) {
      const auto dash = entry.find('-');
      return dash == std::string::npos ? entry : entry.substr(dash + 1);
    }

    /// Name of the first /sys/class/input entry whose device name matches.
    std::vector<std::pair<std::string, std::string>>
    scan_input_nodes() {
      std::vector<std::pair<std::string, std::string>> nodes;
      std::error_code ec;
      const std::filesystem::path root { "/sys/class/input" };
      for (const auto &entry : std::filesystem::directory_iterator { root, ec }) {
        const auto name = entry.path().filename().string();
        if (name.rfind("event", 0) != 0) {
          continue;
        }
        nodes.emplace_back(name, read_attr(entry.path() / "device/name"));
      }
      return nodes;
    }
  }  // namespace

  mapping_t
  plan_mapping(const std::vector<std::string> &enabled_outputs, const std::string &streamed_output) {
    // Windows parity: absolute touch input is expressed over the whole virtual desktop,
    // so the device must not be confined to a single output.
    mapping_t mapping;
    mapping.map_to_workspace = true;

    if (!streamed_output.empty() &&
        std::find(enabled_outputs.begin(), enabled_outputs.end(), streamed_output) != enabled_outputs.end()) {
      mapping.output_name = streamed_output;
    } else if (!enabled_outputs.empty()) {
      // The name only has to point at *an* enabled output: with map_to_workspace the
      // coordinates span the workspace anyway, but KWin drops touch events outright when
      // the device has no output at all.
      mapping.output_name = enabled_outputs.front();
    }
    return mapping;
  }

  std::vector<std::string>
  collect_matching_nodes(const std::vector<std::pair<std::string, std::string>> &nodes, std::string_view device_name) {
    std::vector<std::string> matched;
    for (const auto &[node, name] : nodes) {
      if (name == device_name) {
        matched.push_back(node);
      }
    }
    std::sort(matched.begin(), matched.end());
    return matched;
  }

  std::vector<std::string>
  enabled_outputs() {
    std::vector<std::string> outputs;
    std::error_code ec;
    const std::filesystem::path root { "/sys/class/drm" };
    for (const auto &entry : std::filesystem::directory_iterator { root, ec }) {
      const auto name = entry.path().filename().string();
      if (name.rfind("card", 0) != 0 || name.find('-') == std::string::npos) {
        continue;
      }
      if (read_attr(entry.path() / "status") != "connected" || read_attr(entry.path() / "enabled") != "enabled") {
        continue;
      }
      outputs.push_back(connector_from_entry(name));
    }
    std::sort(outputs.begin(), outputs.end());
    return outputs;
  }

  std::vector<std::string>
  find_event_nodes(std::string_view device_name) {
    return collect_matching_nodes(scan_input_nodes(), device_name);
  }

#if defined(SUNSHINE_HAVE_SDBUS)

  namespace {
    /// How long a freshly created touchscreen may take to show up on the session bus.
    constexpr auto kObjectWaitBudget { std::chrono::milliseconds { 2000 } };
    /// Poll interval while waiting for that object.
    constexpr auto kObjectWaitStep { std::chrono::milliseconds { 50 } };

    /// Owns a user-session bus for the duration of one call. sd-bus is not thread safe,
    /// so every call gets its own connection (same pattern as the clipboard host).
    struct bus_t {
      sd_bus *bus = nullptr;
      bus_t(): bus { sdbus::open_user_bus() } {}
      ~bus_t() {
        if (bus) {
          sd_bus_unref(bus);
        }
      }
      explicit operator bool() const {
        return bus != nullptr;
      }
    };

    /// Write one property on a KWin input-device object.
    bool
    set_property(sd_bus *bus, const std::string &path, const char *property, const char *signature, auto value, std::string *error) {
      sd_bus_error dbus_error = SD_BUS_ERROR_NULL;
      const int rc = sd_bus_set_property(bus, "org.kde.KWin", path.c_str(), "org.kde.KWin.InputDevice", property, &dbus_error, signature, value);
      if (rc < 0) {
        if (error) {
          *error = std::string { property } + ": " +
                   (dbus_error.message ? dbus_error.message : std::strerror(-rc));
        }
        sd_bus_error_free(&dbus_error);
        return false;
      }
      sd_bus_error_free(&dbus_error);
      return true;
    }

    /// Introspection XML of @p path, empty when the object does not exist (yet).
    std::string
    introspect_xml(sd_bus *bus, const std::string &path) {
      sd_bus_error dbus_error = SD_BUS_ERROR_NULL;
      sd_bus_message *reply = nullptr;
      const int rc = sd_bus_call_method(bus, "org.kde.KWin", path.c_str(), "org.freedesktop.DBus.Introspectable",
                                        "Introspect", &dbus_error, &reply, "");
      sd_bus_error_free(&dbus_error);
      if (rc < 0 || !reply) {
        return {};
      }
      const char *xml = nullptr;
      const bool read = sd_bus_message_read(reply, "s", &xml) >= 0 && xml;
      std::string result = read ? xml : std::string {};
      sd_bus_message_unref(reply);
      return result;
    }

    /// One string property, empty when unset or refused.
    std::string
    read_string_property(sd_bus *bus, const std::string &path, const char *property) {
      sd_bus_error dbus_error = SD_BUS_ERROR_NULL;
      char *value = nullptr;
      const int rc = sd_bus_get_property_string(bus, "org.kde.KWin", path.c_str(), "org.kde.KWin.InputDevice",
                                                property, &dbus_error, &value);
      sd_bus_error_free(&dbus_error);
      std::string result = (rc >= 0 && value) ? value : std::string {};
      free(value);
      return result;
    }

    /**
     * Resolve a kernel event node ("event30") to the D-Bus object KWin published for it.
     *
     * @details Older KWin builds name the object after the kernel node; others use a
     *          counter and expose the kernel name as the `sysName` property. Guessing the
     *          path works for the first scheme only, and it fails silently — so try the
     *          direct path first (one call instead of N) and fall back to enumerating the
     *          container's children.
     * @return The object path, or empty when KWin has not published the device yet.
     */
    std::string
    resolve_object_path(sd_bus *bus, const std::string &event_node) {
      constexpr std::string_view base { "/org/kde/KWin/InputDevice/" };
      const std::string direct = std::string { base } + event_node;
      if (!introspect_xml(bus, direct).empty()) {
        return direct;
      }

      const auto children = nodes_from_introspection(introspect_xml(bus, std::string { base }.substr(0, base.size() - 1)));
      for (const auto &child : children) {
        const std::string path = std::string { base } + child;
        if (child == event_node || read_string_property(bus, path, "sysName") == event_node) {
          return path;
        }
      }
      return {};
    }

    enum class map_state_e {
      applied,
      /// KWin has not published the object yet; retrying is worthwhile.
      object_missing,
      /// The object exists but refused a property write; retrying is not.
      refused,
    };

    map_state_e
    apply_on(sd_bus *bus, const std::string &event_node, const mapping_t &mapping, std::string *error) {
      const auto path = resolve_object_path(bus, event_node);
      if (path.empty()) {
        if (error) {
          *error = "KWin has no InputDevice object for " + event_node + " yet";
        }
        return map_state_e::object_missing;
      }

      bool ok = true;
      if (!mapping.output_name.empty()) {
        ok = set_property(bus, path, "outputName", "s", mapping.output_name.c_str(), error) && ok;
      }
      ok = set_property(bus, path, "mapToWorkspace", "b", static_cast<int>(mapping.map_to_workspace), error) && ok;
      return ok ? map_state_e::applied : map_state_e::refused;
    }
  }  // namespace

  std::vector<std::string>
  nodes_from_introspection(std::string_view xml) {
    std::vector<std::string> nodes;
    constexpr std::string_view marker { "<node name=\"" };
    for (auto pos = xml.find(marker); pos != std::string_view::npos; pos = xml.find(marker, pos + marker.size())) {
      const auto begin = pos + marker.size();
      const auto end = xml.find('"', begin);
      if (end == std::string_view::npos) {
        break;
      }
      nodes.emplace_back(xml.substr(begin, end - begin));
    }
    return nodes;
  }

  bool
  available() {
    bus_t session;
    if (!session) {
      return false;
    }

    sd_bus_error dbus_error = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = nullptr;
    // sd-bus has no "name is owned" helper; asking the bus daemon is the documented way.
    const int rc = sd_bus_call_method(session.bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                                      "org.freedesktop.DBus", "GetNameOwner", &dbus_error, &reply, "s", "org.kde.KWin");
    if (reply) {
      sd_bus_message_unref(reply);
    }
    sd_bus_error_free(&dbus_error);
    return rc >= 0;
  }

  bool
  apply(const std::string &event_node, const mapping_t &mapping, std::string *error) {
    bus_t session;
    if (!session) {
      if (error) {
        *error = "no session bus"sv;
      }
      return false;
    }
    return apply_on(session.bus, event_node, mapping, error) == map_state_e::applied;
  }

  void
  sync_our_touch_devices(const std::string &streamed_output) {
    const auto nodes = find_event_nodes(kTouchDeviceName);
    if (nodes.empty()) {
      // The device is created per client; nothing to do before the first session.
      return;
    }

    if (!available()) {
      BOOST_LOG(debug) << "KWin touch mapping: compositor not on the session bus, leaving the device alone"sv;
      return;
    }

    bus_t session;
    if (!session) {
      BOOST_LOG(debug) << "KWin touch mapping: no session bus, leaving the device alone"sv;
      return;
    }

    const auto mapping = plan_mapping(enabled_outputs(), streamed_output);
    const auto deadline = std::chrono::steady_clock::now() + kObjectWaitBudget;
    std::set<std::string> pending { nodes.begin(), nodes.end() };
    std::string error;
    bool waited = false;

    while (!pending.empty()) {
      for (auto it = pending.begin(); it != pending.end();) {
        error.clear();
        switch (apply_on(session.bus, *it, mapping, &error)) {
          case map_state_e::applied:
            BOOST_LOG(info) << "KWin touch mapping: "sv << *it << " -> output "sv << mapping.output_name
                            << " (workspace-wide coordinates)"sv;
            it = pending.erase(it);
            break;
          case map_state_e::refused:
            // Not fatal: an older KWin may not expose the property, and the session still
            // works for pointer input.
            BOOST_LOG(warning) << "KWin touch mapping: compositor refused the mapping for "sv
                               << *it << ": "sv << error;
            it = pending.erase(it);
            break;
          case map_state_e::object_missing:
            waited = true;
            ++it;
            break;
        }
      }

      if (pending.empty() || std::chrono::steady_clock::now() >= deadline) {
        break;
      }
      std::this_thread::sleep_for(kObjectWaitStep);
    }

    if (!pending.empty()) {
      // This is the failure mode from the field: the device exists, we have no mapping, and
      // KWin silently drops every touch event. Say so at warning level instead of debug.
      BOOST_LOG(warning) << "KWin touch mapping: "sv << pending.size()
                         << " synthetic touch device(s) have no compositor object after "sv
                         << kObjectWaitBudget.count() << " ms ("sv << error
                         << "); touch input will be dropped for them"sv;
    } else if (waited) {
      BOOST_LOG(debug) << "KWin touch mapping: device object appeared after waiting"sv;
    }
  }

#else

  std::vector<std::string>
  nodes_from_introspection(std::string_view xml) {
    (void) xml;
    return {};
  }

  bool
  available() {
    return false;
  }

  bool
  apply(const std::string &event_node, const mapping_t &mapping, std::string *error) {
    (void) event_node;
    (void) mapping;
    if (error) {
      *error = "built without sd-bus"sv;
    }
    return false;
  }

  void
  sync_our_touch_devices(const std::string &streamed_output) {
    // Built without libsystemd: there is no session bus to talk to KWin over.
    (void) streamed_output;
  }

#endif

}  // namespace platf::kwin_input
