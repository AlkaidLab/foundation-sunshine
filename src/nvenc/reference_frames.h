/**
 * @file src/nvenc/reference_frames.h
 * @brief NVENC reference buffer negotiation shared by all SDK versions.
 */
#pragma once

#include "src/video_recovery.h"

namespace nvenc {
  struct reference_frames_t {
    std::uint32_t dpb = 0;
    bool rfi = false;

    // The decoder discards dependent frames up to the recovery packet.
    // There must be at least one older reference left after invalidation.
    constexpr video::rfi_result_e
    check_range(std::uint64_t first, std::uint64_t last, std::uint64_t encoded) const {
      using result = video::rfi_result_e;
      if (!rfi) return result::unsupported;
      if (last < first || first > encoded) return result::invalid_range;
      if (dpb <= 1 || encoded - first >= dpb - 1) return result::dpb_limit;
      return result::recovery;
    }
  };

  constexpr reference_frames_t
  negotiate_reference_frames(int video_format, int client_limit, bool multiple_refs, bool rfi) {
    if (!multiple_refs) return { 1, false };
    const auto default_dpb = video_format == 2 ? 8u : 5u;  // AV1 vs H.264/HEVC.
    return { client_limit > 0 ? static_cast<std::uint32_t>(client_limit) : default_dpb, rfi };
  }
}  // namespace nvenc
