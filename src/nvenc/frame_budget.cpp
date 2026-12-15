/**
 * @file src/nvenc/frame_budget.cpp
 * @brief Definitions for the frame budget guard estimator and report store.
 */
#include "frame_budget.h"

#include <algorithm>
#include <mutex>

namespace nvenc {

  namespace {
    /**
     * Estimated encode time per preset in milliseconds per megapixel, indexed by
     * preset number (single NVENC engine). Calibrated from community RTX 50-series
     * measurements (4K60: P1~5.3ms, P7~10.4ms per frame), rounded up to stay
     * conservative on older GPU generations. The guard is a heuristic; users can
     * disable it via `nvenc_frame_budget_guard`.
     */
    constexpr double encode_ms_per_mpix[8] = { 0.0, 0.7, 0.8, 0.9, 1.0, 1.1, 1.2, 1.4 };

    /**
     * Fraction of the frame interval we allow encoding to consume. The rest of the
     * budget belongs to capture, game render and network transmission.
     */
    constexpr double frame_budget_utilization = 0.65;

    /**
     * Throughput multiplier when the GPU exposes more than one NVENC engine
     * (split-frame encoding can spread a frame across engines).
     */
    constexpr double multi_engine_speedup = 1.75;

    // NVENC programming guide, Multi NVENC Split Frame Encoding (ULL tuning).
    // Re-evaluate for each candidate: dropping P5 to P4 can enable implicit split.
    int
    eligible_engines(const split_frame_params &split, int height, int preset, int available) {
      if (available < 2 ||
          (split.video_format != 1 && split.video_format != 2) ||
          (split.video_format == 1 && split.weighted_prediction)) {
        return 1;
      }
      switch (split.mode) {
        case nvenc_split_frame_encoding::driver_decides:
          return preset <= 4 && height >= (split.video_format == 1 ? 2112 : 2048) ? available : 1;
        case nvenc_split_frame_encoding::force_enabled:
          return available;
        case nvenc_split_frame_encoding::two_strips:
          return 2;
        case nvenc_split_frame_encoding::three_strips:
          return std::min(3, available);
        case nvenc_split_frame_encoding::four_strips:
          return std::min(4, available);
        default:
          return 1;
      }
    }
  }  // namespace

  nvenc_two_pass
  resolve_two_pass(nvenc_two_pass requested, int video_format, double fps) {
    if (requested != nvenc_two_pass::automatic) {
      return requested;
    }
    // Include 120000/1001 and its decimal representation (119.88 Hz).
    const bool high_refresh = fps >= 119.88;
    return high_refresh && (video_format == 1 || video_format == 2) ?
             nvenc_two_pass::disabled : nvenc_two_pass::quarter_resolution;
  }

  frame_budget_verdict
  evaluate_frame_budget(int configured_preset, int width, int height, double fps, int num_engines, bool guard_enabled, const split_frame_params &split) {
    frame_budget_verdict verdict;
    verdict.width = width;
    verdict.height = height;
    verdict.fps = fps;
    if (fps <= 0.0 || width <= 0 || height <= 0) {
      verdict.configured_preset = configured_preset;
      verdict.effective_preset = configured_preset;
      verdict.num_engines = eligible_engines(split, height, configured_preset, num_engines);
      return verdict;
    }

    const double mpix = static_cast<double>(width) * height / 1e6;
    const auto estimate = [&](int preset) {
      struct estimate_t {
        int engines;
        double ms;
      };
      const int engines = eligible_engines(split, height, preset, num_engines);
      return estimate_t { engines, encode_ms_per_mpix[preset] * mpix / (engines > 1 ? multi_engine_speedup : 1.0) };
    };

    verdict.budget_ms = 1000.0 / fps * frame_budget_utilization;
    verdict.configured_preset = std::clamp(configured_preset, 1, 7);
    verdict.effective_preset = verdict.configured_preset;
    auto current = estimate(verdict.configured_preset);
    verdict.configured_estimated_ms = current.ms;
    while (guard_enabled && current.ms > verdict.budget_ms && verdict.effective_preset > 1) {
      --verdict.effective_preset;
      current = estimate(verdict.effective_preset);
    }

    verdict.num_engines = current.engines;
    verdict.estimated_ms = current.ms;
    verdict.clamped = verdict.effective_preset != verdict.configured_preset;
    // With the guard off, check P1 directly only if the requested preset is over budget.
    verdict.budget_exceeded_at_floor = current.ms > verdict.budget_ms &&
                                        (verdict.effective_preset == 1 || estimate(1).ms > verdict.budget_ms);
    return verdict;
  }

  namespace {
    std::mutex report_mutex;
    std::optional<frame_budget_verdict> stored_report;
  }  // namespace

  void
  publish_frame_budget_report(const frame_budget_verdict &verdict) {
    std::lock_guard<std::mutex> lock(report_mutex);
    stored_report = verdict;
  }

  std::optional<frame_budget_verdict>
  get_frame_budget_report() {
    std::lock_guard<std::mutex> lock(report_mutex);
    return stored_report;
  }

}  // namespace nvenc
