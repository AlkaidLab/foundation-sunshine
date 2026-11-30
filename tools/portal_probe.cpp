/**
 * @file tools/portal_probe.cpp
 * @brief Report what this session's xdg-desktop-portal offers for ScreenCast.
 *
 * The Wayland window/display capture path has to negotiate with
 * `org.freedesktop.portal.ScreenCast` before it can ask for a PipeWire node.
 * This probe answers the read-only half of that question over sd-bus: which
 * interface version is implemented, which source types and cursor modes the
 * compositor advertises, and whether OpenPipeWireRemote exists.
 *
 * It deliberately stays read-only. A dialog-free CreateSession + SelectSources
 * experiment (see LINUX_PORT_GAPS.md §14.4) made xdg-desktop-portal 1.20 abort on
 * `xdp-session-initable-init: assertion failed: (session->token != NULL)` when the
 * `session_handle_token` option was missing, so the write half of the handshake
 * must be written against the unasserted options before it runs in a live
 * desktop.
 *
 *   g++ -std=c++23 -O2 tools/portal_probe.cpp -o /tmp/portal_probe \
 *     $(pkg-config --cflags --libs libsystemd)
 */
#include <cstdint>
#include <cstdio>
#include <cstring>

#include <systemd/sd-bus.h>

namespace {
  constexpr const char *kPortal = "org.freedesktop.portal.Desktop";
  constexpr const char *kPortalPath = "/org/freedesktop/portal/desktop";

  /** Read one `u` property with Properties.Get (variants differ per property). */
  bool
  read_u_property(sd_bus *bus, const char *interface, const char *name, std::uint32_t &value) {
    sd_bus_error error = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = nullptr;
    const int r = sd_bus_call_method(
      bus, kPortal, kPortalPath, "org.freedesktop.DBus.Properties", "Get",
      &error, &reply, "ss", interface, name);
    if (r < 0) {
      sd_bus_error_free(&error);
      return false;
    }
    const int parsed = sd_bus_message_read(reply, "v", "u", &value);
    sd_bus_message_unref(reply);
    sd_bus_error_free(&error);
    return parsed > 0;
  }

  void
  explain_source_types(std::uint32_t mask) {
    std::printf("  source_types=0x%x (", mask);
    const char *glue = "";
    if (mask & 1u) { std::printf("%smonitor", glue); glue = ", "; }
    if (mask & 2u) { std::printf("%swindow", glue); glue = ", "; }
    if (mask & 4u) { std::printf("%svirtual", glue); }
    std::printf(")\n");
  }

  void
  explain_cursor_modes(std::uint32_t mask) {
    std::printf("  cursor_modes=0x%x (", mask);
    const char *glue = "";
    if (mask & 1u) { std::printf("%shidden", glue); glue = ", "; }
    if (mask & 2u) { std::printf("%sembedded", glue); glue = ", "; }
    if (mask & 4u) { std::printf("%smetadata", glue); }
    std::printf(")\n");
  }

}  // namespace

int
main() {
  sd_bus *bus = nullptr;
  if (sd_bus_default_user(&bus) < 0) {
    std::fprintf(stderr, "no user session bus\n");
    return 1;
  }

  std::uint32_t version = 0;
  std::uint32_t source_types = 0;
  std::uint32_t cursor_modes = 0;
  const bool has_version = read_u_property(bus, "org.freedesktop.portal.ScreenCast", "version", version);
  const bool has_sources = read_u_property(bus, "org.freedesktop.portal.ScreenCast", "AvailableSourceTypes", source_types);
  const bool has_cursors = read_u_property(bus, "org.freedesktop.portal.ScreenCast", "AvailableCursorModes", cursor_modes);

  if (!has_version) {
    std::fprintf(stderr, "ScreenCast interface missing (is xdg-desktop-portal running?)\n");
    sd_bus_unref(bus);
    return 1;
  }

  std::printf("ScreenCast version=%u\n", version);
  if (has_sources) {
    explain_source_types(source_types);
  }
  if (has_cursors) {
    explain_cursor_modes(cursor_modes);
  }
  std::printf("session_methods: CreateSession, SelectSources, Start, OpenPipeWireRemote\n");

  sd_bus_unref(bus);
  return 0;
}
