/**
 * @file src/hdr/hlg_capture_peak.h
 * @brief HLG conversion peak selection and capture startup checks.
 */
#pragma once

#include <algorithm>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include "client_display_capabilities.h"

namespace hdr {
  // An SDR-like startup reading (e.g. 80 nits) would normalize scRGB white
  // to full scale. Use the same range for HLG conversion and dynamic targets.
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
    // The converter owns the sample. A failed or disconnected session must
    // not force the surviving encoders to restart at the next poll.
    [[nodiscard]] std::shared_ptr<const std::uint16_t> record(std::uint16_t peak) {
      auto sample = std::make_shared<const std::uint16_t>(normalize(peak));
      std::lock_guard lock(mutex);
      std::erase_if(pending, [](const auto &entry) { return entry.expired(); });
      pending.emplace_back(sample);
      return sample;
    }

    bool changed(std::uint16_t current) {
      std::lock_guard lock(mutex);
      const bool reinit = std::any_of(pending.begin(), pending.end(), [current](const auto &entry) {
        const auto sample = entry.lock();
        return sample && *sample != normalize(current);
      });
      pending.clear();
      return reinit;
    }

    void reset() {
      std::lock_guard lock(mutex);
      pending.clear();
    }

  private:
    // All unusable readings select the same fallback for a given encoder.
    static std::uint16_t normalize(std::uint16_t peak) {
      return valid_hlg_peak(peak) ? peak : 0;
    }

    std::mutex mutex;
    std::vector<std::weak_ptr<const std::uint16_t>> pending;
  };
}  // namespace hdr
