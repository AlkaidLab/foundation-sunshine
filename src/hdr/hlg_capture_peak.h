/**
 * @file src/hdr/hlg_capture_peak.h
 * @brief HLG conversion peak selection and capture startup checks.
 */
#pragma once

#include <cstdint>
#include <mutex>
#include <optional>

#include "client_display_capabilities.h"

namespace hdr {
  // An SDR-like startup reading (e.g. 80 nits) would normalize scRGB white
  // to full scale. This floor applies only to the HLG inverse OOTF.
  inline bool valid_hlg_peak(float nits) {
    return nits >= 100.0f && nits <= 10000.0f;
  }

  inline float resolve_hlg_peak(std::uint16_t capture, const client_display_capabilities_t &target) {
    if (valid_hlg_peak(capture)) {
      return capture;
    }
    return target.reported && valid_hlg_peak(target.max_nits) ?
             target.max_nits : client_display_capabilities_t::default_max_nits;
  }

  // A shared display can have multiple encoders starting between polls.
  // Only successful first frames and the capture thread touch this state.
  class hlg_capture_baseline_t {
  public:
    void record(std::uint16_t peak) {
      std::lock_guard lock(mutex);
      const auto sample = normalize(peak);
      if (initial && *initial != sample) {
        conflicting = true;
      }
      initial = sample;
    }

    bool changed(std::uint16_t current) {
      std::lock_guard lock(mutex);
      const bool reinit = conflicting || (initial && *initial != normalize(current));
      clear();
      return reinit;
    }

    void reset() {
      std::lock_guard lock(mutex);
      clear();
    }

  private:
    void clear() {
      initial.reset();
      conflicting = false;
    }

    // All unusable readings select the same fallback for a given encoder.
    static std::uint16_t normalize(std::uint16_t peak) {
      return valid_hlg_peak(peak) ? peak : 0;
    }

    std::mutex mutex;
    std::optional<std::uint16_t> initial;
    bool conflicting = false;
  };
}  // namespace hdr
