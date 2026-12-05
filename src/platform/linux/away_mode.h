/**
 * @file src/platform/linux/away_mode.h
 * @brief Away mode on Linux — the counterpart of the Windows ES_AWAYMODE path.
 */
#pragma once

// standard includes
#include <optional>
#include <string>

namespace platf::away_mode {

  /**
   * @brief What "enter" managed to achieve on this session.
   */
  struct status_t {
    /// The idle inhibitor is held, so the system will not suspend on its own.
    bool inhibit_held = false;
    /// The display was switched off (none of the compositor helpers could be used otherwise).
    bool display_off = false;
  };

  /**
   * @brief The command that switches the display off/on, when the session has one.
   * @details Away mode keeps the system awake but darkens the display. On Wayland KDE exposes
   *          that through `kscreen-doctor --dpms`; other Wayland compositors (niri included)
   *          have no equivalent, and X11 needs `xset` which is not installed here, so the caller
   *          only gets a command when one of those paths is usable.
   * @param on Switch the display on instead of off.
   * @param wayland `WAYLAND_DISPLAY` is set.
   * @return The shell command, or nullopt when this session cannot switch the display.
   */
  inline std::optional<std::string>
  display_power_command(bool on, bool wayland) {
    if (wayland) {
      // KDE's kscreen-doctor is the only Wayland compositor helper we know that exposes DPMS;
      // whether it is installed is the caller's problem (run_logged reports a missing binary).
      return std::string { "kscreen-doctor --dpms " } + (on ? "on" : "off");
    }

    // X11 would be `xset dpms force off`, but xset is not part of the base install here and the
    // DPMS extension is not reachable without it (xrandr cannot switch the outputs off).
    return std::nullopt;
  }

  /**
   * @brief Enter away mode: hold an idle inhibitor and darken the display.
   * @details Windows uses ES_AWAYMODE_REQUIRED + SC_MONITORPOWER; the Linux equivalent is
   *          logind's `Inhibit("idle", …)` (the fd must stay open) plus the compositor's DPMS
   *          helper. Both halves are best effort — a session without a system bus or without a
   *          DPMS helper still keeps streaming, it just cannot do that part.
   * @param reason Receives a human readable description of what happened.
   */
  status_t
  enter(std::string &reason);

  /**
   * @brief Leave away mode: drop the inhibitor and switch the display back on.
   */
  void
  exit();

  /**
   * @brief Whether away mode is currently held by this process.
   */
  bool
  active();

}  // namespace platf::away_mode
