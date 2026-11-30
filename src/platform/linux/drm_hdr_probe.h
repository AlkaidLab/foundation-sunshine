/**
 * @file src/platform/linux/drm_hdr_probe.h
 * @brief Read the HDR intent of the DRM connector behind a compositor output.
 *
 * kmsgrab owns its connector and reads the property itself; the Wayland and X11
 * backends only know the output name, so they share this probe to answer
 * platf::display_t::is_hdr() instead of always reporting SDR.
 */
#pragma once

#include <cstdint>
#include <string>

namespace drm_hdr {
  /**
   * @brief Whether an HDR_OUTPUT_METADATA blob selects an HDR transfer function.
   *
   * The blob is the one the compositor wrote, so the verdict matches what the
   * display is actually being fed. Missing or malformed blobs answer false.
   */
  bool
  blob_is_hdr(int drm_fd, std::uint32_t blob_id);

  /**
   * @brief Probe the connector whose name matches a compositor output name.
   *
   * Wayland advertises the DRM connector name ("DP-1") and XRandR uses it too,
   * so an exact or suffix match is enough. Returns false when no connector
   * matches or the connector has no HDR metadata.
   */
  bool
  connector_hdr_enabled(const std::string &output_name);
}  // namespace drm_hdr
