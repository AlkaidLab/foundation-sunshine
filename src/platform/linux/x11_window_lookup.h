/**
 * @file src/platform/linux/x11_window_lookup.h
 * @brief Locate a window on an X11 display and describe its capture area.
 *
 * Split out of x11grab.cpp so the lookup can be exercised against a real (or
 * headless Xvfb) server by tools/x11_lookup_probe.cpp without starting a stream.
 */
#pragma once

#include <optional>
#include <string>

#include <X11/Xlib.h>

namespace linux_x11 {
  /** The root-relative capture area of a window. */
  struct window_rect_t {
    Window id {};
    int x {};
    int y {};
    int width {};
    int height {};
  };

  /** The title of @p window (EWMH _NET_WM_NAME, falling back to WM_NAME). */
  std::string window_title(Display *dpy, Window window);

  /** The capture area of @p window, or nullopt when it is not viewable. */
  std::optional<window_rect_t> window_rect(Display *dpy, Window window);

  /**
   * @brief Find the visible window whose title best matches @p want.
   *
   * The X11 counterpart of display_wgc.cpp's find_window_by_title(): the EWMH
   * client list first, then the root's children when the list is absent.
   */
  std::optional<window_rect_t> find_window_by_title(Display *dpy, const std::string &want);
}  // namespace linux_x11
