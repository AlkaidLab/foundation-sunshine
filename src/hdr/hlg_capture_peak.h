/**
 * @file src/hdr/hlg_capture_peak.h
 * @brief HLG conversion peak selection and capture startup checks.
 */
#pragma once

#include <atomic>
#include <cstdint>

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

  // Polling and encoder setup may run on different threads. If two encoders
  // observed different peaks, at least one needs rebuilding at the next poll.
  class hlg_capture_baseline_t {
  public:
    void record(std::uint16_t peak) {
      const int sample = normalize(peak);
      int previous = pending.load();
      while (previous != sample && previous != conflicting) {
        const int next = previous == unset ? sample : conflicting;
        if (pending.compare_exchange_weak(previous, next)) {
          return;
        }
      }
    }

    bool changed(std::uint16_t current) {
      const int initial = pending.exchange(unset);
      return initial != unset && initial != normalize(current);
    }

    void reset() {
      pending.store(unset);
    }

  private:
    // All unusable readings select the same fallback for a given encoder.
    static int normalize(std::uint16_t peak) {
      return valid_hlg_peak(peak) ? peak : 0;
    }

    static constexpr int unset = -1;
    static constexpr int conflicting = -2;
    std::atomic<int> pending { unset };
  };
}  // namespace hdr
