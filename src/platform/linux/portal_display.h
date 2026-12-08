/**
 * @file src/platform/linux/portal_display.h
 * @brief Wayland capture through the ScreenCast portal plus PipeWire.
 *
 * This is the Wayland counterpart of `x11grab`'s window crop: the compositor decides what is
 * streamed (one monitor or one window, picked in the portal dialog or derived from `window_title`),
 * then hands the frames over as a PipeWire node. Everything above this file keeps seeing the same
 * `display_t` interface as the KMS/Wayland/X11 backends.
 *
 * Requires libsystemd (portal) and libpipewire (frames); without either the factory returns
 * `nullptr` and `misc.cpp` falls back to whole-display capture.
 */
#pragma once

#include <memory>
#include <string>

#include "src/platform/common.h"

namespace platf {
  /**
   * @brief Create a portal-backed display.
   * @param hwdevice_type Must be `mem_type_e::system`; frames arrive in system memory.
   * @param display_name Unused; the portal picks the source.
   * @param config Session configuration (framerate and `capture_target` drive the source type).
   * @return The display, or `nullptr` with a logged reason.
   */
  std::shared_ptr<display_t>
  portal_display(mem_type_e hwdevice_type, const std::string &display_name, const video::config_t &config);

  /**
   * @brief Whether this build can open a portal session (libsystemd + libpipewire present).
   */
  bool
  portal_display_available();
}  // namespace platf
