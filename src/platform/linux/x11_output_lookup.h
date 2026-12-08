/**
 * @file src/platform/linux/x11_output_lookup.h
 * @brief Find the RandR output that covers a point on the X11 root window.
 */
#pragma once

#include <optional>
#include <string>

#include <X11/Xlib.h>

namespace linux_x11 {
  /**
   * @brief Name of the RandR output whose CRTC covers (@p x, @p y).
   *
   * Whole-desktop X11 capture never learns which monitor it is streaming;
   * resolving the output at the root origin lets the HDR probe name a
   * connector instead of giving up. Absent RandR (or a point inside no CRTC)
   * this returns nullopt.
   */
  std::optional<std::string> output_name_at(Display *dpy, int x, int y);
}  // namespace linux_x11
