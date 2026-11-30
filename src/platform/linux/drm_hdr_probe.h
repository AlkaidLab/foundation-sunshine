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
   * @brief HDMI EOTF codes as written into HDR_OUTPUT_METADATA.
   */
  enum class eotf_t : std::uint8_t {
    sdr = 0,  ///< HDMI_EOTF_TRADITIONAL_GAMMA_SDR
    traditional_hdr = 1,  ///< HDMI_EOTF_TRADITIONAL_GAMMA_HDR
    pq = 2,  ///< HDMI_EOTF_SMPTE_ST2084
    hlg = 3,  ///< HDMI_EOTF_BT_2100_HLG
    unsupported = 0xff,
  };

  /**
   * @brief Map a raw EOTF byte, keeping unknown values distinct from SDR.
   */
  constexpr eotf_t
  eotf_of(std::uint8_t raw) {
    switch (raw) {
      case 0: return eotf_t::sdr;
      case 1: return eotf_t::traditional_hdr;
      case 2: return eotf_t::pq;
      case 3: return eotf_t::hlg;
      default: return eotf_t::unsupported;
    }
  }

  /**
   * @brief Whether the EOTF means the display is being fed HDR.
   *
   * Only SDR answers false; everything else is HDR, including the transfer
   * functions no encoder path here supports (traditional gamma, HLG) and EOTFs
   * this build does not know: the metadata says the signal is not SDR, and
   * claiming SDR would hide the mismatch.
   */
  constexpr bool
  eotf_is_hdr(eotf_t eotf) {
    return eotf != eotf_t::sdr;
  }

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
