/**
 * @file src/video.cpp
 * @brief Definitions for video.
 */
// standard includes
#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <deque>
#include <functional>
#include <iterator>
#include <limits>
#include <list>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <thread>
#include <unordered_set>

#include <boost/pointer_cast.hpp>

extern "C" {
#include <libavutil/hdr_dynamic_metadata.h>
#include <libavutil/hdr_dynamic_vivid_metadata.h>
#include <libavutil/imgutils.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
}

// lib includes
#include "amf/amf_encoder.h"
#include "cbs.h"
#include "config.h"
#include "crash/crash.h"
#include "display_device/display_device.h"
#include "display_device/to_string.h"
#include "encoder_probe_guard.h"
#include "encoder_snapshot.h"
#include "globals.h"
#include "hdr/dynamic_hdr_selection.h"
#include "input.h"
#include "logging.h"
#include "nvenc/nvenc_encoder.h"
#include "platform/common.h"
#include "pyrowave/capture_policy.h"
#include "streaming/display_recovery.h"
#include "streaming/perf_recorder.h"
#include "sync.h"
#include "telemetry/telemetry.h"
#include "video.h"
#include "video_dolby_vision.h"
#include "video_hdr_analyzer.h"
#include "video_hdr_metadata.h"
#include "video_idle_policy.h"
#include "video_probe.h"

#ifdef _WIN32
  #include "nvenc/win/nvenc_dynamic_factory.h"
  #include "platform/windows/display.h"
  #include "platform/windows/pyrowave/color_metadata.h"
  #include "platform/windows/pyrowave/cpu_encoder.h"
  #include "platform/windows/pyrowave/gpu_encoder.h"
extern "C" {
  #include <libavutil/hwcontext_d3d11va.h>
}
  #include "platform/windows/display_device/windows_utils.h"
#endif

using namespace std::literals;
namespace video {

  namespace {
    std::mutex hdr_pipeline_status_mutex;
    std::map<std::uint64_t, hdr_pipeline_status_t> hdr_pipeline_statuses;
    std::map<std::uint64_t, std::shared_ptr<nr_change_signal_t>> hdr_pipeline_nr_signals;
    std::atomic<std::uint64_t> next_hdr_pipeline_status_id { 1 };

    std::optional<std::string>
    capture_override_for_encoder_probe() {
#ifdef _WIN32
      // VDD shared-texture producer may not be ready (metadata mapping / KeyedMutex
      // not yet published) at encoder-probe time. Probing the real VDD backend
      // therefore tends to fail on cold start, even though runtime capture works
      // fine once the producer comes up. Fall back to ddx for the probe only;
      // this override is injected per-display via config_t::capture_backend_override
      // so it does not mutate the global config::video.capture used at runtime.
      if (config::video.capture == "vdd") {
        return std::string { "ddx" };
      }
#endif
      return std::nullopt;
    }

    /** Serialises the startup/stream probe with the health check's probes. */
    std::timed_mutex &
    probe_mutex() {
      static std::timed_mutex mutex;
      return mutex;
    }

    /** How long a health-check probe waits for the GPU: one backend of another probe. */
    constexpr auto doctor_probe_wait = 12s;

    /** Every active display with its mode and HDR state, so a launch that changes either one is not mistaken for the last one. */
    std::string
    desktop_facts() {
      const auto devices { display_device::enum_available_devices() };
      std::unordered_set<std::string> active_ids;
      for (const auto &[id, device] : devices) {
        if (device.device_state == display_device::device_state_e::active ||
            device.device_state == display_device::device_state_e::primary) {
          active_ids.insert(id);
        }
      }
      const auto modes = active_ids.empty() ? display_device::device_display_mode_map_t {} : display_device::get_current_display_modes(active_ids);
      std::ostringstream out;
      for (const auto &[id, device] : devices) {
        if (!active_ids.count(id)) {
          continue;
        }
        out << id << ' ' << device.display_name << ' ';
        if (const auto mode = modes.find(id); mode != modes.end()) {
          out << mode->second.resolution.width << 'x' << mode->second.resolution.height << '@'
              << mode->second.refresh_rate.numerator << '/' << mode->second.refresh_rate.denominator;
        }
        else {
          out << "mode?";
        }
        out << ' ' << display_device::to_string(device.hdr_state) << ';';
      }
      return out.str();
    }

    /** The options whose change can change what the probe finds. config::video is only rewritten by parse and by the temporary swap, which forgets the memo. */
    std::string
    probe_options_digest() {
      std::ostringstream out;
      out << "encoder=" << config::video.encoder << ";hevc=" << config::video.hevc_mode << ";av1=" << config::video.av1_mode
          << ";adapter=" << config::video.adapter_name << ";output=" << config::video.output_name << ";hdr_prep=" << config::video.hdr_prep
          << ";target=" << config::video.capture_target << ";amd_ltr_frames=" << config::video.amd.amd_ltr_frames;
      return out.str();
    }

    /** True when at least one display is active, or when the platform cannot tell; writes nothing. */
    bool
    any_display_active() {
      const auto devices { display_device::enum_available_devices() };
      if (devices.empty()) {
        return true;
      }
      return std::any_of(std::begin(devices), std::end(devices), [](const auto &device) {
        return device.second.device_state == display_device::device_state_e::active ||
               device.second.device_state == display_device::device_state_e::primary;
      });
    }

    /**
     * @brief Check if we can allow probing for the encoders.
     * @return True if there should be no issues with the probing, false if we should prevent it.
     */
    bool
    allow_encoder_probing() {
      const auto devices { display_device::enum_available_devices() };

      // If there are no devices, then either the API is not working correctly or OS does not support the lib.
      // Either way we should not block the probing in this case as we can't tell what's wrong.
      if (devices.empty()) {
        return true;
      }

      // Since Windows 11 24H2, it is possible that there will be no active devices present
      // for some reason (probably a bug). Trying to probe encoders in such a state locks/breaks the DXGI
      // and also the display device for Windows. So we must have at least 1 active device.
      const bool at_least_one_device_is_active = std::any_of(std::begin(devices), std::end(devices), [](const auto &device) {
        // If device has additional info, it is active.
        return device.second.device_state == display_device::device_state_e::active ||
               device.second.device_state == display_device::device_state_e::primary;
      });

      if (at_least_one_device_is_active) {
        return true;
      }

      BOOST_LOG(error) << "No display devices are active at the moment! Cannot probe the encoders.";
      telemetry::report_error("E_NO_DISPLAY_FOR_PROBE");
      last_encoder_probe_result = {
        probe_error_e::no_active_display,
        "No active display devices are available for capture.",
        "Turn on a physical display, enable a virtual display, or set Sunshine display/VDD options to Auto and try again."
      };
      return false;
    }
  }  // namespace

  std::uint64_t
  register_hdr_pipeline_status(const hdr_pipeline_status_t &status) {
    const auto id = next_hdr_pipeline_status_id.fetch_add(1, std::memory_order_relaxed);
    auto registered = status;
    registered.id = id;

    std::lock_guard lock { hdr_pipeline_status_mutex };
    hdr_pipeline_statuses[id] = std::move(registered);
    auto signal = std::make_shared<nr_change_signal_t>();
    signal->raise(true);
    hdr_pipeline_nr_signals.emplace(id, std::move(signal));
    return id;
  }

  void
  update_hdr_pipeline_status(std::uint64_t id, const hdr_pipeline_status_t &status) {
    if (id == 0) {
      return;
    }

    auto updated = status;
    updated.id = id;
    std::lock_guard lock { hdr_pipeline_status_mutex };
    if (hdr_pipeline_statuses.contains(id)) {
      updated.nr_requested_enabled = hdr_pipeline_statuses[id].nr_requested_enabled;
      updated.nr_requested_scale_percent = hdr_pipeline_statuses[id].nr_requested_scale_percent;
      updated.nr_requested_intensity = hdr_pipeline_statuses[id].nr_requested_intensity;
      updated.nr_requested_ui_correction = hdr_pipeline_statuses[id].nr_requested_ui_correction;
      updated.nr_requested_motion_quality = hdr_pipeline_statuses[id].nr_requested_motion_quality;
      updated.nr_requested_style = hdr_pipeline_statuses[id].nr_requested_style;
      updated.nr_requested_skin_structure_strength = hdr_pipeline_statuses[id].nr_requested_skin_structure_strength;
      updated.nr_requested_auto_mask = hdr_pipeline_statuses[id].nr_requested_auto_mask;
      updated.nr_request_revision = hdr_pipeline_statuses[id].nr_request_revision;
      hdr_pipeline_statuses[id] = std::move(updated);
    }
  }

  int
  request_nr_enabled(std::uint64_t id, bool enabled, std::optional<int> scale_percent,
    std::optional<float> intensity, std::optional<bool> ui_correction, std::optional<int> motion_quality, std::optional<int> style,
    std::optional<float> skin_structure_strength, std::optional<bool> auto_mask) {
    if (scale_percent && !platf::valid_nr_scale(*scale_percent)) return 400;
    if (intensity && (!std::isfinite(*intensity) || *intensity < 0.0f || *intensity > 1.0f)) return 400;
    if (style && (*style < 0 || *style > 4)) return 400;
    if (skin_structure_strength && (!std::isfinite(*skin_structure_strength) || *skin_structure_strength < 0 || *skin_structure_strength > 1)) return 400;
    if (motion_quality && (*motion_quality < 0 || *motion_quality > 3)) return 400;
    std::lock_guard lock { hdr_pipeline_status_mutex };
    const auto it = hdr_pipeline_statuses.find(id);
    if (it == hdr_pipeline_statuses.end()) return 404;
    if (!it->second.nr_toggle_supported) return 409;
    it->second.nr_requested_enabled = enabled;
    if (scale_percent) it->second.nr_requested_scale_percent = *scale_percent;
    if (intensity) it->second.nr_requested_intensity = *intensity;
    if (ui_correction) it->second.nr_requested_ui_correction = *ui_correction;
    if (motion_quality) it->second.nr_requested_motion_quality = *motion_quality;
    if (style) it->second.nr_requested_style = *style;
    if (skin_structure_strength) it->second.nr_requested_skin_structure_strength = *skin_structure_strength;
    if (auto_mask) it->second.nr_requested_auto_mask = *auto_mask;
    ++it->second.nr_request_revision;
    const auto signal = hdr_pipeline_nr_signals.at(id);
    signal->raise(true);
    return 202;
  }

  std::optional<nr_request_t>
  requested_nr_settings(std::uint64_t id, std::optional<bool> global_enabled) {
    std::lock_guard lock { hdr_pipeline_status_mutex };
    const auto it = hdr_pipeline_statuses.find(id);
    if (it == hdr_pipeline_statuses.end() || !it->second.nr_toggle_supported) return std::nullopt;
    if (global_enabled && it->second.nr_requested_enabled != *global_enabled) {
      it->second.nr_requested_enabled = *global_enabled;
      ++it->second.nr_request_revision;
    }
    return nr_request_t { it->second.nr_requested_enabled, it->second.nr_requested_scale_percent,
      it->second.nr_requested_intensity, it->second.nr_requested_ui_correction,
      it->second.nr_requested_motion_quality, it->second.nr_request_revision,
      it->second.nr_requested_style, it->second.nr_requested_skin_structure_strength, it->second.nr_requested_auto_mask };
  }

  std::shared_ptr<nr_change_signal_t>
  nr_change_signal(std::uint64_t id) {
    std::lock_guard lock { hdr_pipeline_status_mutex };
    const auto it = hdr_pipeline_nr_signals.find(id);
    return it == hdr_pipeline_nr_signals.end() ? nullptr : it->second;
  }

  void
  notify_nr_change() {
    std::vector<std::shared_ptr<nr_change_signal_t>> signals;
    {
      std::lock_guard lock { hdr_pipeline_status_mutex };
      signals.reserve(hdr_pipeline_nr_signals.size());
      for (const auto &[id, signal] : hdr_pipeline_nr_signals) {
        signals.push_back(signal);
      }
    }
    for (const auto &signal : signals) {
      signal->raise(true);
    }
  }

  bool
  rollback_nr_settings(std::uint64_t id, const nr_request_t &failed, const nr_request_t &previous) {
    std::lock_guard lock { hdr_pipeline_status_mutex };
    const auto it = hdr_pipeline_statuses.find(id);
    if (it == hdr_pipeline_statuses.end() || !it->second.nr_requested_enabled ||
        it->second.nr_request_revision != failed.revision) return false;
    it->second.nr_requested_scale_percent = previous.scale_percent;
    it->second.nr_requested_intensity = previous.intensity;
    it->second.nr_requested_ui_correction = previous.ui_correction;
    it->second.nr_requested_motion_quality = previous.motion_quality;
    it->second.nr_requested_style = previous.style;
    it->second.nr_requested_skin_structure_strength = previous.skin_structure_strength;
    it->second.nr_requested_auto_mask = previous.auto_mask;
    ++it->second.nr_request_revision;
    const auto signal = hdr_pipeline_nr_signals.at(id);
    signal->raise(true);
    return true;
  }

  void
  unregister_hdr_pipeline_status(std::uint64_t id) {
    if (id == 0) {
      return;
    }

    std::lock_guard lock { hdr_pipeline_status_mutex };
    hdr_pipeline_statuses.erase(id);
    hdr_pipeline_nr_signals.erase(id);
  }

  std::vector<hdr_pipeline_status_t>
  get_hdr_pipeline_statuses() {
    std::lock_guard lock { hdr_pipeline_status_mutex };
    std::vector<hdr_pipeline_status_t> statuses;
    statuses.reserve(hdr_pipeline_statuses.size());
    for (const auto &[id, status] : hdr_pipeline_statuses) {
      statuses.push_back(status);
    }
    return statuses;
  }

  int
  encoder_bitrate_from_total_bitrate(int total_bitrate_kbps, int fec_percentage) {
    return streaming::encoder_bitrate(total_bitrate_kbps, std::max(0, fec_percentage));
  }

  int
  encoder_bitrate_for_total_request(int requested_total_bitrate_kbps, int max_total_bitrate_kbps, int fec_percentage) {
    auto capped_total_bitrate_kbps = requested_total_bitrate_kbps;
    if (max_total_bitrate_kbps > 0) {
      capped_total_bitrate_kbps = std::min(capped_total_bitrate_kbps, max_total_bitrate_kbps);
    }

    return encoder_bitrate_from_total_bitrate(capped_total_bitrate_kbps, fec_percentage);
  }

  int
  cap_initial_encoder_bitrate(int initial_encoder_bitrate_kbps, int max_total_bitrate_kbps, int fec_percentage) {
    if (max_total_bitrate_kbps <= 0) {
      return initial_encoder_bitrate_kbps;
    }

    return std::min(
      initial_encoder_bitrate_kbps,
      encoder_bitrate_from_total_bitrate(max_total_bitrate_kbps, fec_percentage));
  }

  std::chrono::duration<double, std::milli>
  minimum_frame_time_for_vrr(int stream_fps, int minimum_fps_target) {
    if (minimum_fps_target > 0) {
      return std::chrono::duration<double, std::milli> { 1000.0 / minimum_fps_target };
    }

    return std::chrono::duration<double, std::milli> { 2000.0 / std::max(stream_fps, 1) };
  }

  input_activity_boost_policy_t
  make_input_activity_boost_policy(const input_activity_boost_config_t &config) {
    input_activity_boost_policy_t policy {};
    policy.configured =
      config.variable_refresh_rate &&
      config.enabled &&
      config.boost_fps > 0 &&
      config.window_ms > 0;

    if (!policy.configured) {
      return policy;
    }

    policy.fps = std::min(config.boost_fps, std::max(config.stream_fps, 1));
    policy.frame_time = std::chrono::duration<double, std::milli> { 1000.0 / policy.fps };
    policy.useful = config.minimum_fps_target == 0 || policy.fps > config.minimum_fps_target;

    return policy;
  }

  std::chrono::duration<double, std::milli>
  effective_minimum_frame_time(
    const std::chrono::duration<double, std::milli> &base_minimum_frame_time,
    const input_activity_boost_policy_t &input_activity_boost_policy,
    bool input_boost_active,
    int minimum_fps_target) {
    if (!input_boost_active || !input_activity_boost_policy.useful) {
      return base_minimum_frame_time;
    }

    if (minimum_fps_target > 0) {
      return std::min(base_minimum_frame_time, input_activity_boost_policy.frame_time);
    }

    return input_activity_boost_policy.frame_time;
  }

  void
  free_ctx(AVCodecContext *ctx) {
    avcodec_free_context(&ctx);
  }

  void
  free_frame(AVFrame *frame) {
    av_frame_free(&frame);
  }

  void
  free_buffer(AVBufferRef *ref) {
    av_buffer_unref(&ref);
  }

  namespace nv {

    enum class profile_h264_e : int {
      high = 2,  ///< High profile
      high_444p = 3,  ///< High 4:4:4 Predictive profile
    };

    enum class profile_hevc_e : int {
      main = 0,  ///< Main profile
      main_10 = 1,  ///< Main 10 profile
      rext = 2,  ///< Rext profile
    };

  }  // namespace nv

  namespace qsv {

    enum class profile_h264_e : int {
      high = 100,  ///< High profile
      high_444p = 244,  ///< High 4:4:4 Predictive profile
    };

    enum class profile_hevc_e : int {
      main = 1,  ///< Main profile
      main_10 = 2,  ///< Main 10 profile
      rext = 4,  ///< RExt profile
    };

    enum class profile_av1_e : int {
      main = 1,  ///< Main profile
      high = 2,  ///< High profile
    };

  }  // namespace qsv

  util::Either<avcodec_buffer_t, int>
  dxgi_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *);
  util::Either<avcodec_buffer_t, int>
  vaapi_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *);
  util::Either<avcodec_buffer_t, int>
  cuda_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *);
  util::Either<avcodec_buffer_t, int>
  vt_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *);
  util::Either<avcodec_buffer_t, int>
  vulkan_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *);

  namespace {
    /**
     * @brief Whether the analyzer can read this pixel format.
     * @details All of them are 10-bit; P010 and YUV444P16 keep their codes in
     *          the high bits of each little-endian 16-bit word, while FFmpeg's
     *          planar P10 formats (what the software encoder converts to, and
     *          what VAAPI/CUDA download to) are LSB-aligned. Unpacking both
     *          with the same shift would read bits 15..6 of the planar formats,
     *          i.e. a black frame.
     */
    bool
    luminance_analysis_format_supported(AVPixelFormat fmt) {
      return fmt == AV_PIX_FMT_P010LE || fmt == AV_PIX_FMT_YUV420P10LE || fmt == AV_PIX_FMT_YUV444P10LE || fmt == AV_PIX_FMT_YUV444P16LE;
    }

    /// Whether the format needs a 6-bit shift before the histogram counts it.
    bool
    luminance_analysis_format_is_msb_aligned(AVPixelFormat fmt) {
      return fmt == AV_PIX_FMT_P010LE || fmt == AV_PIX_FMT_YUV444P16LE;
    }

    /**
     * @brief Hand a converted frame to the shared max(R,G,B) analyzer.
     * @details The Windows analyzer runs a compute shader over scRGB frames and sees
     *          true per-pixel max(R,G,B); here the same quantity is reconstructed from
     *          the YCbCr planes on the CPU, for both the PQ and the HLG transfer.
     *          The arithmetic lives in video_hdr_analyzer.h so it is unit tested
     *          without a capture device.
     */
    void
    analyze_luminance_frame(AVFrame *sw_frame, const video::sunshine_colorspace_t &colorspace, float peak_nits,
      platf::hdr_frame_luminance_stats_t &stats, std::uint64_t &sequence) {
      const auto fmt = (AVPixelFormat) sw_frame->format;
      if (!luminance_analysis_format_supported(fmt)) {
        return;
      }
      if (!sw_frame->data[0] || sw_frame->linesize[0] <= 0 || sw_frame->width <= 0 || sw_frame->height <= 0) {
        return;
      }

      hdr_analyzer::frame_t frame;
      frame.width = sw_frame->width;
      frame.height = sw_frame->height;
      frame.shift = luminance_analysis_format_is_msb_aligned(fmt) ? 6 : 0;
      frame.chroma_subsample = (fmt == AV_PIX_FMT_P010LE || fmt == AV_PIX_FMT_YUV420P10LE) ? 2 : 1;
      frame.limited_range = sw_frame->color_range != AVCOL_RANGE_JPEG;
      frame.transfer = video::colorspace_is_hlg(colorspace) ? hdr_analyzer::transfer_e::hlg : hdr_analyzer::transfer_e::pq;
      frame.hlg_peak_nits = peak_nits;
      // PQ content is BT.2020 almost by definition; only an explicit BT.709-family
      // tag switches the matrix.
      frame.bt2020 = !(sw_frame->colorspace == AVCOL_SPC_BT709 || sw_frame->colorspace == AVCOL_SPC_BT470BG ||
                        sw_frame->colorspace == AVCOL_SPC_SMPTE170M || sw_frame->colorspace == AVCOL_SPC_SMPTE240M);
      frame.y = { reinterpret_cast<const std::uint16_t *>(sw_frame->data[0]), sw_frame->linesize[0] / (int) sizeof(std::uint16_t) };
      if (sw_frame->data[1] && sw_frame->data[2] && sw_frame->linesize[1] > 0 && sw_frame->linesize[2] > 0) {
        frame.cb = { reinterpret_cast<const std::uint16_t *>(sw_frame->data[1]), sw_frame->linesize[1] / (int) sizeof(std::uint16_t) };
        frame.cr = { reinterpret_cast<const std::uint16_t *>(sw_frame->data[2]), sw_frame->linesize[2] / (int) sizeof(std::uint16_t) };
      }

      hdr_analyzer::analyze(frame, stats, sequence);
    }
  }  // namespace

  class avcodec_software_encode_device_t: public platf::avcodec_encode_device_t {
  public:
    int
    convert(platf::img_t &img) override {
      // If we need to add aspect ratio padding, we need to scale into an intermediate output buffer
      bool requires_padding = (sw_frame->width != sws_output_frame->width || sw_frame->height != sws_output_frame->height);

      // Setup the input frame using the caller's img_t
      sws_input_frame->data[0] = img.data;
      sws_input_frame->linesize[0] = img.row_pitch;

      // Perform color conversion and scaling to the final size
      auto status = sws_scale_frame(sws.get(), requires_padding ? sws_output_frame.get() : sw_frame.get(), sws_input_frame.get());
      if (status < 0) {
        char string[AV_ERROR_MAX_STRING_SIZE];
        BOOST_LOG(error) << "Couldn't scale frame: "sv << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status);
        return -1;
      }

      // If we require aspect ratio padding, copy the output frame into the final padded frame
      if (requires_padding) {
        auto fmt_desc = av_pix_fmt_desc_get((AVPixelFormat) sws_output_frame->format);
        auto planes = av_pix_fmt_count_planes((AVPixelFormat) sws_output_frame->format);
        for (int plane = 0; plane < planes; plane++) {
          auto shift_h = plane == 0 ? 0 : fmt_desc->log2_chroma_h;
          auto shift_w = plane == 0 ? 0 : fmt_desc->log2_chroma_w;
          auto offset = ((offsetW >> shift_w) * fmt_desc->comp[plane].step) + (offsetH >> shift_h) * sw_frame->linesize[plane];

          // Copy line-by-line to preserve leading padding for each row
          for (int line = 0; line < sws_output_frame->height >> shift_h; line++) {
            memcpy(sw_frame->data[plane] + offset + (line * sw_frame->linesize[plane]),
              sws_output_frame->data[plane] + (line * sws_output_frame->linesize[plane]),
              (size_t) (sws_output_frame->width >> shift_w) * fmt_desc->comp[plane].step);
          }
        }
      }

      // If frame is not a software frame, it means we still need to transfer from main memory
      // to vram memory
      if (frame->hw_frames_ctx) {
        auto status = av_hwframe_transfer_data(frame, sw_frame.get(), 0);
        if (status < 0) {
          char string[AV_ERROR_MAX_STRING_SIZE];
          BOOST_LOG(error) << "Failed to transfer image data to hardware frame: "sv << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status);
          return -1;
        }
      }

      if (luminance_analysis_enabled &&
          ++luminance_analysis_counter >= hdr_metadata::hdr_analysis_interval) {
        // Sample at the Windows cadence: the shared temporal filters key off
        // sample_sequence, so analyzing every frame would advance them (and the
        // Vivid startup gate) four times faster for the same content. The frames
        // in between keep the previous statistics, which those filters ignore.
        luminance_analysis_counter = 0;
        analyze_luminance_frame(sw_frame.get(), colorspace, luminance_analysis_peak_nits, hdr_luminance_stats, luminance_sequence);
      }

      return 0;
    }

    int
    set_frame(AVFrame *frame, AVBufferRef *hw_frames_ctx) override {
      this->frame = frame;

      // If it's a hwframe, allocate buffers for hardware
      if (hw_frames_ctx) {
        hw_frame.reset(frame);

        if (av_hwframe_get_buffer(hw_frames_ctx, frame, 0)) return -1;
      }
      else {
        sw_frame.reset(frame);
      }

      return 0;
    }

    void
    apply_colorspace() override {
      auto avcodec_colorspace = avcodec_colorspace_from_sunshine_colorspace(colorspace);
      sws_setColorspaceDetails(sws.get(),
        sws_getCoefficients(SWS_CS_DEFAULT), 0,
        sws_getCoefficients(avcodec_colorspace.software_format), avcodec_colorspace.range - 1,
        0, 1 << 16, 1 << 16);
    }

    /**
     * When preserving aspect ratio, ensure that padding is black
     */
    void
    prefill() {
      auto frame = sw_frame ? sw_frame.get() : this->frame;
      av_frame_get_buffer(frame, 0);
      av_frame_make_writable(frame);
      ptrdiff_t linesize[4] = { frame->linesize[0], frame->linesize[1], frame->linesize[2], frame->linesize[3] };
      av_image_fill_black(frame->data, linesize, (AVPixelFormat) frame->format, frame->color_range, frame->width, frame->height);
    }

    int
    init(int in_width, int in_height, AVFrame *frame, AVPixelFormat format, bool hardware) {
      // If the device used is hardware, yet the image resides on main memory
      if (hardware) {
        sw_frame.reset(av_frame_alloc());

        sw_frame->width = frame->width;
        sw_frame->height = frame->height;
        sw_frame->format = format;
      }
      else {
        this->frame = frame;
      }

      // Fill aspect ratio padding in the destination frame
      prefill();

      auto out_width = frame->width;
      auto out_height = frame->height;

      // Ensure aspect ratio is maintained
      auto scalar = std::fminf((float) out_width / in_width, (float) out_height / in_height);
      out_width = in_width * scalar;
      out_height = in_height * scalar;

      sws_input_frame.reset(av_frame_alloc());
      sws_input_frame->width = in_width;
      sws_input_frame->height = in_height;
      sws_input_frame->format = AV_PIX_FMT_BGR0;

      sws_output_frame.reset(av_frame_alloc());
      sws_output_frame->width = out_width;
      sws_output_frame->height = out_height;
      sws_output_frame->format = format;

      // Result is always positive
      offsetW = (frame->width - out_width) / 2;
      offsetH = (frame->height - out_height) / 2;

      sws.reset(sws_alloc_context());
      if (!sws) {
        return -1;
      }

      AVDictionary *options { nullptr };
      av_dict_set_int(&options, "srcw", sws_input_frame->width, 0);
      av_dict_set_int(&options, "srch", sws_input_frame->height, 0);
      av_dict_set_int(&options, "src_format", sws_input_frame->format, 0);
      av_dict_set_int(&options, "dstw", sws_output_frame->width, 0);
      av_dict_set_int(&options, "dsth", sws_output_frame->height, 0);
      av_dict_set_int(&options, "dst_format", sws_output_frame->format, 0);
      av_dict_set_int(&options, "sws_flags", SWS_LANCZOS | SWS_ACCURATE_RND, 0);
      av_dict_set_int(&options, "threads", config::video.min_threads, 0);

      auto status = av_opt_set_dict(sws.get(), &options);
      av_dict_free(&options);
      if (status < 0) {
        char string[AV_ERROR_MAX_STRING_SIZE];
        BOOST_LOG(error) << "Failed to set SWS options: "sv << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status);
        return -1;
      }

      status = sws_init_context(sws.get(), nullptr, nullptr);
      if (status < 0) {
        char string[AV_ERROR_MAX_STRING_SIZE];
        BOOST_LOG(error) << "Failed to initialize SWS: "sv << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status);
        return -1;
      }

      return 0;
    }

    // Store ownership when frame is hw_frame
    avcodec_frame_t hw_frame;

    avcodec_frame_t sw_frame;
    avcodec_frame_t sws_input_frame;
    avcodec_frame_t sws_output_frame;
    sws_t sws;

    // Set alongside colorspace when HDR10+ dynamic metadata is enabled and
    // this device can feed the analyzer (see make_avcodec_encode_session).
    bool luminance_analysis_enabled = false;

    /// Display peak feeding HLG's OOTF in the analyzer (PQ ignores it).
    float luminance_analysis_peak_nits = 1000.0f;
    std::uint64_t luminance_sequence = 0;
    int luminance_analysis_counter = 0;

    // Offset of input image to output frame in pixels
    int offsetW;
    int offsetH;
  };

  enum flag_e : uint32_t {
    DEFAULT = 0,  ///< Default flags
    PARALLEL_ENCODING = 1 << 1,  ///< Capture and encoding can run concurrently on separate threads
    H264_ONLY = 1 << 2,  ///< When HEVC is too heavy
    LIMITED_GOP_SIZE = 1 << 3,  ///< Some encoders don't like it when you have an infinite GOP_SIZE. e.g. VAAPI
    SINGLE_SLICE_ONLY = 1 << 4,  ///< Never use multiple slices. Older intel iGPU's ruin it for everyone else
    CBR_WITH_VBR = 1 << 5,  ///< Use a VBR rate control mode to simulate CBR
    RELAXED_COMPLIANCE = 1 << 6,  ///< Use FF_COMPLIANCE_UNOFFICIAL compliance mode
    NO_RC_BUF_LIMIT = 1 << 7,  ///< Don't set rc_buffer_size
    REF_FRAMES_INVALIDATION = 1 << 8,  ///< Support reference frames invalidation
    ALWAYS_REPROBE = 1 << 9,  ///< This is an encoder of last resort and we want to aggressively probe for a better one
    YUV444_SUPPORT = 1 << 10,  ///< Encoder may support 4:4:4 chroma sampling depending on hardware
    ASYNC_TEARDOWN = 1 << 11,  ///< Encoder supports async teardown on a different thread
  };

  class frame_timestamp_ring_t {
  public:
    void
    store(
      uint64_t frame_index,
      std::optional<std::chrono::steady_clock::time_point> timestamp,
      std::optional<platf::frame_pipeline_trace_t> pipeline_trace, unsigned fec_percentage) {
      auto &entry = entries[frame_index % entries.size()];
      entry.frame_index = frame_index;
      entry.timestamp = timestamp;
      entry.pipeline_trace = std::move(pipeline_trace);
      entry.fec_percentage = fec_percentage;
    }

    std::optional<std::chrono::steady_clock::time_point>
    lookup(uint64_t frame_index) const {
      const auto &entry = entries[frame_index % entries.size()];
      if (entry.frame_index != frame_index) {
        return std::nullopt;
      }
      return entry.timestamp;
    }

    std::optional<platf::frame_pipeline_trace_t>
    lookup_trace(uint64_t frame_index) const {
      const auto &entry = entries[frame_index % entries.size()];
      if (entry.frame_index != frame_index) {
        return std::nullopt;
      }
      return entry.pipeline_trace;
    }

    unsigned
    lookup_fec(uint64_t frame_index) const {
      const auto &entry = entries[frame_index % entries.size()];
      return entry.frame_index == frame_index ? entry.fec_percentage : 0;
    }

  private:
    // Encoder output can lag submission; keep recent per-frame timing data without heap churn.
    struct entry_t {
      uint64_t frame_index = std::numeric_limits<uint64_t>::max();
      std::optional<std::chrono::steady_clock::time_point> timestamp;
      std::optional<platf::frame_pipeline_trace_t> pipeline_trace;
      unsigned fec_percentage = 0;
    };

    std::array<entry_t, 256> entries {};
  };

  class avcodec_encode_session_t: public encode_session_t {
  public:
    avcodec_encode_session_t() = default;
    avcodec_encode_session_t(
      avcodec_ctx_t &&avcodec_ctx,
      std::unique_ptr<platf::avcodec_encode_device_t> encode_device,
      uint16_t dynamic_metadata_target_peak_nits,
      int inject):
        avcodec_ctx { std::move(avcodec_ctx) },
        device { std::move(encode_device) },
        dynamic_metadata_target_peak_nits { dynamic_metadata_target_peak_nits },
        inject { inject } {}

    avcodec_encode_session_t(avcodec_encode_session_t &&other) noexcept = default;
    ~avcodec_encode_session_t() {
      if (hdr_status_id != 0) {
        unregister_hdr_pipeline_status(hdr_status_id);
        hdr_status_id = 0;
      }

      // Flush any remaining frames in the encoder
      if (avcodec_send_frame(avcodec_ctx.get(), nullptr) == 0) {
        packet_raw_avcodec pkt;
        while (avcodec_receive_packet(avcodec_ctx.get(), pkt.av_packet) == 0);
      }

      // Order matters here because the context relies on the hwdevice still being valid
      avcodec_ctx.reset();
      device.reset();
    }

    // Ensure objects are destroyed in the correct order
    avcodec_encode_session_t &
    operator=(avcodec_encode_session_t &&other) {
      bitrate_budget = std::move(other.bitrate_budget);
      device = std::move(other.device);
      avcodec_ctx = std::move(other.avcodec_ctx);
      replacements = std::move(other.replacements);
      frame_timestamps = std::move(other.frame_timestamps);
      dynamic_metadata_temporal = std::move(other.dynamic_metadata_temporal);
      dynamic_metadata_target_peak_nits = other.dynamic_metadata_target_peak_nits;
      dolby_vision_ = std::move(other.dolby_vision_);
      vivid_splice_enabled = other.vivid_splice_enabled;
      vivid_codec = other.vivid_codec;
      staged_vivid_units = std::move(other.staged_vivid_units);
      hdr_status = std::move(other.hdr_status);
      hdr_status_id = other.hdr_status_id;
      other.hdr_status_id = 0;
      hw_analysis_enabled = other.hw_analysis_enabled;
      hw_analysis_counter = other.hw_analysis_counter;
      hw_analysis_sequence = other.hw_analysis_sequence;
      hw_analysis_frame = std::move(other.hw_analysis_frame);

      inject = other.inject;

      return *this;
    }

    int
    convert(platf::img_t &img) override {
      if (!device) return -1;
      return device->convert(img);
    }

    std::shared_ptr<safe::signal_t>
    nr_change_event() override {
      return device ? device->nr_change_event() : nullptr;
    }

    void
    apply_nr_change() override {
      if (device) device->apply_nr_change();
    }

    void
    request_idr_frame() override {
      if (device && device->frame) {
        auto &frame = device->frame;
        frame->pict_type = AV_PICTURE_TYPE_I;
        frame->flags |= AV_FRAME_FLAG_KEY;
      }
    }

    void
    request_normal_frame() override {
      if (device && device->frame) {
        auto &frame = device->frame;
        frame->pict_type = AV_PICTURE_TYPE_NONE;
        frame->flags &= ~AV_FRAME_FLAG_KEY;
      }
    }

    void
    invalidate_ref_frames(int64_t first_frame, int64_t last_frame) override {
      BOOST_LOG(error) << "Encoder doesn't support reference frame invalidation";
      request_idr_frame();
    }

    bool
    supports_bitrate_update() const {
      const std::string_view codec = avcodec_ctx && avcodec_ctx->codec ? avcodec_ctx->codec->name : "";
      return codec == "libx264" || codec.ends_with("_qsv") || codec.ends_with("_nvenc");
    }

    bool
    set_bitrate(int bitrate_kbps) override {
      if (!avcodec_ctx || bitrate_kbps <= 0) return false;
      // These FFmpeg backends consume bitrate changes during encoding. Merely
      // writing AVCodecContext fields is not a reconfiguration contract for
      // other backends (e.g. libx265/libsvtav1).
      if (!supports_bitrate_update()) return false;
      auto bitrate = static_cast<int64_t>(bitrate_kbps) * 1000;

      // Scale the VBV window with the new rate, the way the native Windows NVENC
      // path does (nvEncReconfigureEncoder with a proportional vbvBufferSize).
      // A window sized for the old rate starves a higher one and lets a lower
      // one burst, which is what makes a client-side bitrate change look like it
      // had no effect.
      if (avcodec_ctx->rc_buffer_size > 0 && avcodec_ctx->bit_rate > 0) {
        const auto scaled = static_cast<int64_t>(avcodec_ctx->rc_buffer_size) * bitrate / avcodec_ctx->bit_rate;
        avcodec_ctx->rc_buffer_size = static_cast<int>(std::max<int64_t>(scaled, 100'000));  // floor: 100 kbit
      }

      // Update AVCodecContext fields (for software encoders and as fallback).
      // Note: dynamic bitrate changes for the AMF path are handled inside the
      // native amf_d3d11 encoder via amf_d3d11::set_bitrate(), so the legacy
      // FFmpeg-AMF reach-into-priv_data hack has been removed.
      avcodec_ctx->bit_rate = bitrate;
      avcodec_ctx->rc_max_rate = bitrate;
      avcodec_ctx->rc_min_rate = bitrate;

      // FFmpeg's nvenc reads these per frame (reconfig_encoder() ->
      // nvEncReconfigureEncoder, resetEncoder + forceIDR), so logging the
      // encoder-visible values is what proves the request reached rate control.
      // The rate handed in is already the encoder share of the session budget:
      // streaming::bitrate_budget_t deducts audio, overhead and FEC upstream, so
      // re-applying the FEC percentage here would double-count it.
      BOOST_LOG(info) << "AVCodec encoder bitrate set to: " << bitrate_kbps
                      << " Kbps, VBV: " << avcodec_ctx->rc_buffer_size << " bits";
      return true;
    }

    void
    set_dynamic_param(const dynamic_param_t &param) override {
      if (!avcodec_ctx) return;

      switch (param.type) {
        case dynamic_param_type_e::RESOLUTION:
          // 分辨率变更需要重新初始化编码器
          BOOST_LOG(info) << "AVCodec encoder: Resolution change requested (requires encoder reinitialization)";
          break;
        case dynamic_param_type_e::FPS:
          // FPS变更需要重新配置编码器
          BOOST_LOG(info) << "AVCodec encoder: FPS change requested: " << param.value.float_value
                          << " fps (requires encoder reconfiguration)";
          break;
        case dynamic_param_type_e::BITRATE: {
          // 码率调整通过set_bitrate处理
          set_bitrate(param.value.int_value);
          break;
        }
        case dynamic_param_type_e::QP: {
          // 设置量化参数
          if (param.value.int_value >= 0 && param.value.int_value <= 51) {
            avcodec_ctx->qmin = param.value.int_value;
            avcodec_ctx->qmax = param.value.int_value;
            BOOST_LOG(info) << "AVCodec encoder QP changed to: " << param.value.int_value;
          }
          else {
            BOOST_LOG(warning) << "Invalid QP value: " << param.value.int_value << " (must be 0-51)";
          }
          break;
        }
        case dynamic_param_type_e::VBV_BUFFER_SIZE: {
          // 设置VBV缓冲区大小
          if (param.value.int_value > 0) {
            avcodec_ctx->rc_buffer_size = param.value.int_value * 1000;  // 转换为bps
            BOOST_LOG(info) << "AVCodec encoder VBV buffer size changed to: " << param.value.int_value << " Kbps";
          }
          break;
        }
        default:
          BOOST_LOG(warning) << "AVCodec encoder: Unsupported dynamic parameter type: " << (int) param.type;
          break;
      }
    }

    avcodec_ctx_t avcodec_ctx;
    std::unique_ptr<platf::avcodec_encode_device_t> device;

    std::shared_ptr<const std::vector<packet_raw_t::replace_t>> replacements;
    frame_timestamp_ring_t frame_timestamps;

    // Scene-aware temporal state is session-local so a new stream cannot inherit
    // metadata history from the previous stream.
    hdr_metadata::dynamic_metadata_temporal_state_t dynamic_metadata_temporal;
    uint16_t dynamic_metadata_target_peak_nits = 1000;

    // inject sps/vps data into idr pictures
    int inject;

    // Dolby Vision P8.1 RPU state; inert unless the session negotiated it and
    // the analyzer can feed L1 (see make_avcodec_encode_session).
    dolby_vision::rpu_injector_t dolby_vision_;

    // HDR Vivid (CUVA) carriage. FFmpeg has no Vivid T.35 serializer (only a
    // parser), so unlike HDR10+ the payload cannot ride the frame side data;
    // it is built from the filtered analyzer output and spliced into the
    // access unit, exactly like the Dolby Vision RPU above. Inert unless the
    // negotiated colorspace/format can carry Vivid.
    // Whether an HDR10+ side data block may be attached at all: without a
    // usable analyzer there is nothing to carry, and attaching the block would
    // ship its placeholder values as real metadata (see
    // update_hdr_dynamic_metadata).
    bool hdr10plus_side_data_wanted = false;

    bool vivid_splice_enabled = false;
    hdr_bitstream::codec_e vivid_codec {};
    // Keyed by the submitted frame index, which comes back as the packet pts.
    std::unordered_map<std::uint64_t, std::vector<std::uint8_t>> staged_vivid_units;

    // Linux hardware encode devices (VAAPI/CUDA) convert inside the platform
    // device, so the software device's CPU analyzer never sees a frame and
    // those sessions would ship no dynamic HDR metadata at all. When that is
    // the case the session samples the hardware frame and reuses the analyzer;
    // any failure disables the path for the session (see
    // analyze_hw_frame_if_due).
    bool hw_analysis_enabled = false;
    int hw_analysis_counter = 0;
    std::uint64_t hw_analysis_sequence = 0;
    avcodec_frame_t hw_analysis_frame;

    /**
     * @brief Feed the analyzer from a hardware frame.
     * @details Downloads one in four frames - the interval the Windows capture
     *          analysis uses - into a cached software frame and runs the same
     *          CPU analyzer as the software device. The first failure disables
     *          the path for this session, so the stream simply carries no
     *          dynamic metadata instead of failing.
     */
    void
    analyze_hw_frame_if_due() {
      if (!hw_analysis_enabled || !device || !device->frame) {
        return;
      }
      if (++hw_analysis_counter < hdr_metadata::hdr_analysis_interval) {
        return;
      }
      hw_analysis_counter = 0;

      if (!hw_analysis_frame) {
        hw_analysis_frame.reset(av_frame_alloc());
        if (!hw_analysis_frame) {
          disable_hw_analysis("cannot allocate the sampling frame"sv);
          return;
        }
      }

      // An empty frame is allocated by the transfer itself, using the hardware
      // frames context' sw_format; the buffers are then reused.
      const int status = av_hwframe_transfer_data(hw_analysis_frame.get(), device->frame, 0);
      if (status < 0) {
        char error[AV_ERROR_MAX_STRING_SIZE] { 0 };
        disable_hw_analysis(av_make_error_string(error, sizeof(error), status));
        return;
      }

      const auto format = static_cast<AVPixelFormat>(hw_analysis_frame->format);
      if (!luminance_analysis_format_supported(format)) {
        // 8-bit hardware frames carry no PQ signal worth analyzing.
        disable_hw_analysis("the hardware frame samples as a format without 10-bit luma"sv);
        return;
      }

      analyze_luminance_frame(hw_analysis_frame.get(), device->colorspace, static_cast<float>(dynamic_metadata_target_peak_nits),
        device->hdr_luminance_stats, hw_analysis_sequence);
    }

    // Runtime HDR status published to the WebUI (GET /api/runtime/hdr). Only
    // used on Linux, where the session - not a capture device - owns the
    // analysis; Windows registers from its capture path instead.
    hdr_pipeline_status_t hdr_status;
    std::uint64_t hdr_status_id = 0;

    /**
     * @brief Register (first call) or refresh this session's runtime status.
     */
    void
    publish_hdr_status() {
      if (hdr_status.hdr_mode.empty() || hdr_status.hdr_mode == "sdr") {
        return;
      }

      if (hdr_status_id == 0) {
        hdr_status_id = register_hdr_pipeline_status(hdr_status);
      }
      else {
        update_hdr_pipeline_status(hdr_status_id, hdr_status);
      }
    }

    void
    disable_hw_analysis(std::string_view reason) {
      hw_analysis_enabled = false;
      if (device) {
        device->hdr_luminance_analysis_available = false;
      }
      BOOST_LOG(warning) << "HDR luminance analysis disabled for this session: "sv << reason;
    }
  };

  /**
   * Whether the HDR luminance analyzer can be trusted to produce samples for this
   * encode device: the user has not turned it off and the capture backend actually
   * implements it.
   */
  /**
   * @brief Whether the CPU analyzer knows this transfer function.
   * @details PQ is absolute nits; HLG needs the inverse OETF + OOTF, which
   *          video_hdr_analyzer.h implements for both.
   */
  inline bool
  hdr_luminance_transfer_analyzable(const sunshine_colorspace_t &colorspace) {
    return colorspace_is_pq(colorspace) || colorspace_is_hlg(colorspace);
  }

  inline bool
  hdr_luminance_analysis_usable(bool device_supports_analysis) {
    return config::video.hdr_luminance_analysis != "off" && device_supports_analysis;
  }

  /**
   * Report a vivid_startup_gate_t transition. Shared so the two native encoder
   * paths cannot drift into describing the same decision differently in the log.
   */
  void
  log_vivid_gate_transition(
    const char *encoder_name,
    hdr_metadata::vivid_startup_gate_t::transition_e transition,
    const hdr_metadata::vivid_startup_gate_t &gate,
    const platf::hdr_frame_luminance_stats_t &stats) {
    using transition_e = hdr_metadata::vivid_startup_gate_t::transition_e;

    switch (transition) {
      case transition_e::ready:
        BOOST_LOG(info) << encoder_name << ": HDR Vivid startup guard ready after "
                        << gate.consecutive_samples()
                        << " independent samples; first encoded HLG frame will be IDR with Vivid"
                        << " (avg=" << stats.avg_maxrgb
                        << " nits, max=" << stats.max_maxrgb
                        << " nits, P10=" << stats.percentile_10_pq
                        << ", P90=" << stats.percentile_90_pq << ')';
        break;
      case transition_e::timed_out:
        BOOST_LOG(warning) << encoder_name << ": HDR Vivid startup guard timed out after "
                           << hdr_metadata::vivid_startup_gate_t::PREROLL_TIMEOUT.count()
                           << " ms; temporarily starting as plain HLG while analysis continues"
                           << " (samples=" << gate.consecutive_samples()
                           << '/' << hdr_metadata::vivid_startup_guard_t::REQUIRED_SAMPLES
                           << ", sequence=" << stats.sample_sequence
                           << ", valid=" << stats.valid
                           << ", avg=" << stats.avg_maxrgb
                           << " nits, max=" << stats.max_maxrgb << " nits)";
        break;
      case transition_e::recovered:
        BOOST_LOG(info) << encoder_name << ": HDR Vivid startup guard recovered after plain-HLG fallback; "
                        << "switching to Vivid at IDR"
                        << " (samples=" << gate.consecutive_samples()
                        << '/' << hdr_metadata::vivid_startup_guard_t::REQUIRED_SAMPLES
                        << ", sequence=" << stats.sample_sequence
                        << ", valid=" << stats.valid
                        << ", avg=" << stats.avg_maxrgb
                        << " nits, max=" << stats.max_maxrgb << " nits)";
        break;
      case transition_e::none:
        break;
    }
  }

  class nvenc_encode_session_t: public encode_session_t {
  public:
    nvenc_encode_session_t(std::unique_ptr<platf::nvenc_encode_device_t> encode_device, const config_t &config):
        device(std::move(encode_device)),
        vivid_gate(
          device ? device->colorspace : sunshine_colorspace_t {},
          config.videoFormat,
          device && hdr_luminance_analysis_usable(device->hdr_luminance_analysis_available) &&
            hdr_metadata::negotiated_formats_for(
              device ? device->colorspace : sunshine_colorspace_t {},
              config.videoFormat,
              config.dynamic_hdr_format,
              config.dynamic_hdr_additional_payloads).vivid) {
      if (vivid_gate.prerolling()) {
        BOOST_LOG(info) << "NVENC: holding HLG startup for stable HDR Vivid metadata ("
                        << hdr_metadata::vivid_startup_guard_t::REQUIRED_SAMPLES
                        << " independent samples, "
                        << hdr_metadata::vivid_startup_gate_t::PREROLL_TIMEOUT.count()
                        << " ms timeout)";
      }
    }

    /// Session-level Dolby Vision state; inert until the negotiated session
    /// enables it in make_nvenc_encode_session().
    dolby_vision::rpu_injector_t dolby_vision_;

    void
    report_dolby_vision_output(bool injected) {
      if (device) device->report_dolby_vision_output(injected, dolby_vision_.enabled());
    }

    int
    convert(platf::img_t &img) override {
      if (!device) return -1;
      return device->convert(img);
    }

    std::shared_ptr<safe::signal_t>
    nr_change_event() override {
      return device ? device->nr_change_event() : nullptr;
    }

    void
    apply_nr_change() override {
      if (device) device->apply_nr_change();
    }

    void
    request_idr_frame() override {
      force_idr = true;
    }

    void
    request_normal_frame() override {
      force_idr = false;
    }

    void
    invalidate_ref_frames(int64_t first_frame, int64_t last_frame) override {
      if (!device || !device->nvenc) return;

      if (!device->nvenc->invalidate_ref_frames(first_frame, last_frame)) {
        force_idr = true;
      }
    }

    bool
    set_bitrate(int bitrate_kbps) override {
      return device && device->nvenc && device->nvenc->set_bitrate(bitrate_kbps);
    }

    void
    set_dynamic_param(const dynamic_param_t &param) override {
      if (!device || !device->nvenc) return;

      switch (param.type) {
        case dynamic_param_type_e::RESOLUTION:
          // 分辨率变更需要重新初始化编码器，这里只记录日志
          BOOST_LOG(info) << "NVENC encoder: Resolution change requested (requires encoder reinitialization)";
          break;
        case dynamic_param_type_e::FPS:
          // FPS变更需要重新配置编码器
          BOOST_LOG(info) << "NVENC encoder: FPS change requested: " << param.value.float_value
                          << " fps (requires encoder reconfiguration)";
          break;
        case dynamic_param_type_e::BITRATE: {
          // 码率调整通过set_bitrate处理
          set_bitrate(param.value.int_value);
          break;
        }
        case dynamic_param_type_e::QP: {
          // NVENC的QP调整需要通过重新配置编码器
          BOOST_LOG(info) << "NVENC encoder QP change requested: " << param.value.int_value
                          << " (requires encoder reconfiguration)";
          break;
        }
        case dynamic_param_type_e::ADAPTIVE_QUANTIZATION: {
          // 自适应量化开关
          BOOST_LOG(info) << "NVENC encoder adaptive quantization change requested: " << param.value.bool_value;
          break;
        }
        case dynamic_param_type_e::MULTI_PASS: {
          // 多遍编码设置
          BOOST_LOG(info) << "NVENC encoder multi-pass change requested: " << param.value.int_value;
          break;
        }
        case dynamic_param_type_e::VBV_BUFFER_SIZE: {
          // VBV缓冲区大小
          BOOST_LOG(info) << "NVENC encoder VBV buffer size change requested: " << param.value.int_value << " Kbps";
          break;
        }
        default:
          BOOST_LOG(warning) << "NVENC encoder: Unsupported dynamic parameter type: " << (int) param.type;
          break;
      }
    }

    nvenc::nvenc_encoded_frame
    encode_frame(uint64_t frame_index) {
      if (!device || !device->nvenc) return {};

      using decision_e = hdr_metadata::vivid_startup_gate_t::decision_e;
      using dv_action_e = dolby_vision::rpu_injector_t::startup_action_e;
      const auto now = std::chrono::steady_clock::now();
      // Collect completed analysis before either gate observes it. DV 8.4 also
      // uses HLG/Vivid, so both timeouts must advance before any hold returns.
      if (dolby_vision_.startup_pending()) {
        device->collect_hdr_luminance_stats();
      }
      const auto dv_action = dolby_vision_.prepare_frame(device->hdr_luminance_stats, now);
      const auto gated = vivid_gate.observe(device->hdr_luminance_stats, now);
      if (dv_action == dv_action_e::idr || dv_action == dv_action_e::timed_out) {
        force_idr = true;
      }
      if (gated.transition != hdr_metadata::vivid_startup_gate_t::transition_e::none) {
        // The stream's metadata content changes here, so the client needs a fresh
        // IDR rather than a P frame that references pre-transition pictures.
        force_idr = true;
        log_vivid_gate_transition("NVENC", gated.transition, vivid_gate, device->hdr_luminance_stats);
      }
      if (gated.decision == decision_e::hold || dv_action == dv_action_e::hold) {
        // Keep converting so the asynchronous analyzer advances, without
        // sending a startup IDR before its dynamic metadata is ready.
        return { {}, frame_index, false, false };
      }

      // Pass per-frame HDR luminance stats to NVENC for dynamic metadata injection
      if (gated.decision == decision_e::emit && device->hdr_luminance_stats.valid) {
        device->nvenc->set_luminance_stats(device->hdr_luminance_stats);
      }

      // Stage this frame's Dolby Vision RPU keyed by the submitted index; the
      // splice happens when the encoded access unit surfaces.
      dolby_vision_.stage(frame_index, device->hdr_luminance_stats);

      auto result = device->nvenc->encode_frame(frame_index, force_idr);
      force_idr = false;
      return result;
    }

    void
    track_frame_timestamp(
      uint64_t frame_index,
      std::optional<std::chrono::steady_clock::time_point> frame_timestamp,
      std::optional<platf::frame_pipeline_trace_t> pipeline_trace) {
      frame_timestamps.store(frame_index, frame_timestamp, std::move(pipeline_trace), fec_percentage());
    }

    std::optional<std::chrono::steady_clock::time_point>
    resolve_frame_timestamp(uint64_t frame_index) const {
      return frame_timestamps.lookup(frame_index);
    }

    std::optional<platf::frame_pipeline_trace_t>
    resolve_frame_trace(uint64_t frame_index) const {
      return frame_timestamps.lookup_trace(frame_index);
    }

    unsigned
    resolve_frame_fec(uint64_t frame_index) const {
      return frame_timestamps.lookup_fec(frame_index);
    }

  private:
    std::unique_ptr<platf::nvenc_encode_device_t> device;
    frame_timestamp_ring_t frame_timestamps;
    hdr_metadata::vivid_startup_gate_t vivid_gate;
    bool force_idr = false;
  };

  class amf_encode_session_t: public encode_session_t {
  public:
    amf_encode_session_t(std::unique_ptr<platf::amf_encode_device_t> encode_device, const config_t &config):
        device(std::move(encode_device)),
        vivid_gate(
          device ? device->colorspace : sunshine_colorspace_t {},
          config.videoFormat,
          device && hdr_luminance_analysis_usable(device->hdr_luminance_analysis_available) &&
            hdr_metadata::negotiated_formats_for(
              device ? device->colorspace : sunshine_colorspace_t {},
              config.videoFormat,
              config.dynamic_hdr_format,
              config.dynamic_hdr_additional_payloads).vivid) {
      if (vivid_gate.prerolling()) {
        BOOST_LOG(info) << "AMF: holding HLG startup for stable HDR Vivid metadata ("
                        << hdr_metadata::vivid_startup_guard_t::REQUIRED_SAMPLES
                        << " independent samples, "
                        << hdr_metadata::vivid_startup_gate_t::PREROLL_TIMEOUT.count()
                        << " ms timeout)";
      }
    }

    /// Session-level Dolby Vision state; inert until the negotiated session
    /// enables it in make_amf_encode_session().
    dolby_vision::rpu_injector_t dolby_vision_;

    void
    report_dolby_vision_output(bool injected) {
      if (device) device->report_dolby_vision_output(injected, dolby_vision_.enabled());
    }

    int
    convert(platf::img_t &img) override {
      if (!device) return -1;
      return device->convert(img);
    }

    std::shared_ptr<safe::signal_t>
    nr_change_event() override {
      return device ? device->nr_change_event() : nullptr;
    }

    void
    apply_nr_change() override {
      if (device) device->apply_nr_change();
    }

    void
    request_idr_frame() override {
      force_idr = true;
    }

    void
    request_normal_frame() override {
      force_idr = false;
    }

    void
    invalidate_ref_frames(int64_t first_frame, int64_t last_frame) override {
      if (!device || !device->amf) return;

      if (!device->amf->invalidate_ref_frames(first_frame, last_frame)) {
        force_idr = true;
      }
    }

    bool
    set_bitrate(int bitrate_kbps) override {
      return device && device->amf && device->amf->set_bitrate(bitrate_kbps);
    }

    void
    set_dynamic_param(const dynamic_param_t &param) override {
      if (!device || !device->amf) return;

      switch (param.type) {
        case dynamic_param_type_e::BITRATE:
          set_bitrate(param.value.int_value);
          break;
        default:
          break;
      }
    }

    amf::amf_encoded_frame
    encode_frame(uint64_t frame_index) {
      if (!device || !device->amf) return {};

      using decision_e = hdr_metadata::vivid_startup_gate_t::decision_e;
      using dv_action_e = dolby_vision::rpu_injector_t::startup_action_e;
      const auto now = std::chrono::steady_clock::now();
      if (dolby_vision_.startup_pending()) {
        device->collect_hdr_luminance_stats();
      }
      const auto dv_action = dolby_vision_.prepare_frame(device->hdr_luminance_stats, now);
      const auto gated = vivid_gate.observe(device->hdr_luminance_stats, now);
      if (dv_action == dv_action_e::idr || dv_action == dv_action_e::timed_out) {
        force_idr = true;
      }
      if (gated.transition != hdr_metadata::vivid_startup_gate_t::transition_e::none) {
        force_idr = true;
        log_vivid_gate_transition("AMF", gated.transition, vivid_gate, device->hdr_luminance_stats);
      }
      if (gated.decision == decision_e::hold || dv_action == dv_action_e::hold) {
        // Keep converting during preroll, as in the NVENC path.
        amf::amf_encoded_frame held;
        held.frame_index = frame_index;
        return held;
      }

      if (gated.decision == decision_e::emit && device->hdr_luminance_stats.valid) {
        device->amf->set_luminance_stats(device->hdr_luminance_stats);
      }

      // Stage this frame's Dolby Vision RPU keyed by the submitted index; the
      // splice happens when the encoded access unit surfaces.
      dolby_vision_.stage(frame_index, device->hdr_luminance_stats);

      auto result = device->amf->encode_frame(frame_index, force_idr);
      force_idr = false;
      return result;
    }

    bool
    has_pending_output() const {
      return device && device->amf && device->amf->has_pending_output();
    }

    amf::amf_encoded_frame
    receive_frame() {
      return device && device->amf ? device->amf->receive_frame() : amf::amf_encoded_frame {};
    }

    void
    track_frame_timestamp(
      uint64_t frame_index,
      std::optional<std::chrono::steady_clock::time_point> frame_timestamp,
      std::optional<platf::frame_pipeline_trace_t> pipeline_trace) {
      frame_timestamps.store(frame_index, frame_timestamp, std::move(pipeline_trace), fec_percentage());
    }

    std::optional<std::chrono::steady_clock::time_point>
    resolve_frame_timestamp(uint64_t frame_index) const {
      return frame_timestamps.lookup(frame_index);
    }

    std::optional<platf::frame_pipeline_trace_t>
    resolve_frame_trace(uint64_t frame_index) const {
      return frame_timestamps.lookup_trace(frame_index);
    }

    unsigned
    resolve_frame_fec(uint64_t frame_index) const {
      return frame_timestamps.lookup_fec(frame_index);
    }

  private:
    std::unique_ptr<platf::amf_encode_device_t> device;
    frame_timestamp_ring_t frame_timestamps;
    hdr_metadata::vivid_startup_gate_t vivid_gate;
    bool force_idr = false;
  };

  struct sync_session_ctx_t {
    safe::signal_t *join_event;
    safe::mail_raw_t::event_t<bool> shutdown_event;
    safe::mail_raw_t::queue_t<packet_t> packets;
    safe::mail_raw_t::event_t<bool> idr_events;
    safe::mail_raw_t::event_t<hdr_info_t> hdr_events;
    safe::mail_raw_t::event_t<input::touch_port_t> touch_port_events;

    config_t config;
    int frame_nr;
    std::uint64_t channel_data;
  };

  struct sync_session_t {
    sync_session_ctx_t *ctx;
    std::unique_ptr<encode_session_t> session;
    std::shared_ptr<safe::signal_t> nr_change_event;
  };

  using encode_session_ctx_queue_t = safe::queue_t<sync_session_ctx_t>;
  using encode_e = platf::capture_e;

  struct captured_frame_t {
    std::shared_ptr<platf::img_t> image;
    bool is_replay { false };
  };

  using captured_frame_event_t = std::shared_ptr<safe::event_t<captured_frame_t>>;

  struct capture_ctx_t {
    captured_frame_event_t images;
    config_t config;
  };

  struct capture_thread_async_ctx_t {
    std::shared_ptr<safe::queue_t<capture_ctx_t>> capture_ctx_queue;
    std::thread capture_thread;

    safe::signal_t reinit_event;
    // A backend failure can request a shared-display reinitialization without
    // making the encoder thread own or replace the capture display directly.
    std::atomic_bool force_system_capture { false };
    sync_util::sync_t<pyrowave::capture_policy_t> capture_policy;
    std::shared_ptr<const encoder_t> encoder_hold;  ///< the snapshot this capture thread runs with; a later probe cannot change or free it
    const encoder_t *encoder_p;
    sync_util::sync_t<std::weak_ptr<platf::display_t>> display_wp;
  };

  struct capture_thread_sync_ctx_t {
    encode_session_ctx_queue_t encode_session_ctx_queue { 30 };
  };

  int
  start_capture_sync(capture_thread_sync_ctx_t &ctx);
  void
  end_capture_sync(capture_thread_sync_ctx_t &ctx);
  int
  start_capture_async(capture_thread_async_ctx_t &ctx);
  void
  end_capture_async(capture_thread_async_ctx_t &ctx);

  // Keep a reference counter to ensure the capture thread only runs when other threads have a reference to the capture thread
  auto capture_thread_async = safe::make_shared<capture_thread_async_ctx_t>(start_capture_async, end_capture_async);
  auto capture_thread_sync = safe::make_shared<capture_thread_sync_ctx_t>(start_capture_sync, end_capture_sync);

#ifdef _WIN32
  encoder_t nvenc {
    "nvenc"sv,
    std::make_unique<encoder_platform_formats_nvenc>(
      platf::mem_type_e::dxgi,
      platf::pix_fmt_e::nv12, platf::pix_fmt_e::p010,
      platf::pix_fmt_e::ayuv, platf::pix_fmt_e::yuv444p16),
    {
      {},  // Common options
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "av1_nvenc"s,
    },
    {
      {},  // Common options
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "hevc_nvenc"s,
    },
    {
      {},  // Common options
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "h264_nvenc"s,
    },
    PARALLEL_ENCODING | REF_FRAMES_INVALIDATION | YUV444_SUPPORT | ASYNC_TEARDOWN  // flags
  };
#elif !defined(__APPLE__)
  encoder_t nvenc {
    "nvenc"sv,
  #ifdef _WIN32
    std::make_unique<encoder_platform_formats_avcodec>(
      AV_HWDEVICE_TYPE_D3D11VA, AV_HWDEVICE_TYPE_NONE,
      AV_PIX_FMT_D3D11,
      AV_PIX_FMT_NV12, AV_PIX_FMT_P010,
      // YUV 4:4:4 (probe-gated on hardware): planar input, with 10-bit carried
      // in the 16-bit shifted container (NV_ENC_BUFFER_FORMAT_YUV444_10BIT)
      AV_PIX_FMT_YUV444P, AV_PIX_FMT_YUV444P16,
      dxgi_init_avcodec_hardware_input_buffer),
  #else
    // The native NVENC encoder talks to the driver directly and takes host-memory frames, so the
    // capture backends stay on plain system-memory displays (no CUDA/EGL dependency).
    std::make_unique<encoder_platform_formats_nvenc>(
      platf::mem_type_e::system,
      platf::pix_fmt_e::nv12, platf::pix_fmt_e::p010,
      platf::pix_fmt_e::ayuv, platf::pix_fmt_e::yuv444p16),
  #endif
    {
      // Common options
      {
        { "delay"s, 0 },
        { "forced-idr"s, 1 },
        { "zerolatency"s, 1 },
        { "surfaces"s, 1 },
        { "cbr_padding"s, false },
        { "preset"s, &config::video.nv_legacy.preset },
        { "tune"s, 3 /* NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY */ },
        { "rc"s, 0x2 /* NV_ENC_PARAMS_RC_CBR */ },
        { "multipass"s, &config::video.nv_legacy.multipass },
        { "aq"s, &config::video.nv_legacy.aq },
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "av1_nvenc"s,
    },
    {
      // Common options
      {
        { "delay"s, 0 },
        { "forced-idr"s, 1 },
        { "zerolatency"s, 1 },
        { "surfaces"s, 1 },
        { "cbr_padding"s, false },
        { "preset"s, &config::video.nv_legacy.preset },
        { "tune"s, 3 /* NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY */ },
        { "rc"s, 0x2 /* NV_ENC_PARAMS_RC_CBR */ },
        { "multipass"s, &config::video.nv_legacy.multipass },
        { "aq"s, &config::video.nv_legacy.aq },
      },
      {
        // SDR-specific options
        { "profile"s, (int) nv::profile_hevc_e::main },
      },
      {
        // HDR-specific options
        { "profile"s, (int) nv::profile_hevc_e::main_10 },
      },
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "hevc_nvenc"s,
    },
    {
      {
        { "delay"s, 0 },
        { "forced-idr"s, 1 },
        { "zerolatency"s, 1 },
        { "surfaces"s, 1 },
        { "cbr_padding"s, false },
        { "preset"s, &config::video.nv_legacy.preset },
        { "tune"s, 3 /* NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY */ },
        { "rc"s, 0x2 /* NV_ENC_PARAMS_RC_CBR */ },
        { "coder"s, &config::video.nv_legacy.h264_coder },
        { "multipass"s, &config::video.nv_legacy.multipass },
        { "aq"s, &config::video.nv_legacy.aq },
      },
      {
        // SDR-specific options
        { "profile"s, (int) nv::profile_h264_e::high },
      },
      {},  // HDR-specific options
      {
        // YUV444 SDR-specific options
        // The SDR profile override above applies to 4:4:4 sessions as well;
        // replace it (same dict key) with the profile h264_nvenc needs for 4:4:4.
        // That is NVENC's own enum (high444p = 3), not FFmpeg's generic
        // AV_PROFILE_H264_HIGH_444_PREDICTIVE (244): the encoder's "profile"
        // option only accepts 0-5, so 244 made h264_nvenc refuse to open
        // ("Value 244.000000 for parameter 'profile' out of range").
        { "profile"s, (int) nv::profile_h264_e::high_444p },
      },
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "h264_nvenc"s,
    },
    PARALLEL_ENCODING | YUV444_SUPPORT
  };
#endif

#ifdef _WIN32
  encoder_t quicksync {
    "quicksync"sv,
    std::make_unique<encoder_platform_formats_avcodec>(
      AV_HWDEVICE_TYPE_D3D11VA, AV_HWDEVICE_TYPE_QSV,
      AV_PIX_FMT_QSV,
      AV_PIX_FMT_NV12, AV_PIX_FMT_P010,
      AV_PIX_FMT_VUYX, AV_PIX_FMT_XV30,
      dxgi_init_avcodec_hardware_input_buffer),
    {
      // Common options
      {
        { "preset"s, &config::video.qsv.qsv_preset },
        { "forced_idr"s, 1 },
        { "async_depth"s, 1 },
        { "low_delay_brc"s, 1 },
        { "low_power"s, 1 },
      },
      {
        // SDR-specific options
        { "profile"s, (int) qsv::profile_av1_e::main },
      },
      {
        // HDR-specific options
        { "profile"s, (int) qsv::profile_av1_e::main },
      },
      {
        // YUV444 SDR-specific options
        { "profile"s, (int) qsv::profile_av1_e::high },
      },
      {
        // YUV444 HDR-specific options
        { "profile"s, (int) qsv::profile_av1_e::high },
      },
      {},  // Fallback options
      "av1_qsv"s,
    },
    {
      // Common options
      {
        { "preset"s, &config::video.qsv.qsv_preset },
        { "forced_idr"s, 1 },
        { "async_depth"s, 1 },
        { "low_delay_brc"s, 1 },
        { "low_power"s, 1 },
        { "recovery_point_sei"s, 0 },
        { "pic_timing_sei"s, 0 },
      },
      {
        // SDR-specific options
        { "profile"s, (int) qsv::profile_hevc_e::main },
      },
      {
        // HDR-specific options
        { "profile"s, (int) qsv::profile_hevc_e::main_10 },
      },
      {
        // YUV444 SDR-specific options
        { "profile"s, (int) qsv::profile_hevc_e::rext },
      },
      {
        // YUV444 HDR-specific options
        { "profile"s, (int) qsv::profile_hevc_e::rext },
      },
      {
        // Fallback options
        { "low_power"s, []() { return config::video.qsv.qsv_slow_hevc ? 0 : 1; } },
      },
      "hevc_qsv"s,
    },
    {
      // Common options
      {
        { "preset"s, &config::video.qsv.qsv_preset },
        { "cavlc"s, &config::video.qsv.qsv_cavlc },
        { "forced_idr"s, 1 },
        { "async_depth"s, 1 },
        { "low_delay_brc"s, 1 },
        { "low_power"s, 1 },
        { "recovery_point_sei"s, 0 },
        { "vcm"s, 1 },
        { "pic_timing_sei"s, 0 },
        { "max_dec_frame_buffering"s, 1 },
      },
      {
        // SDR-specific options
        { "profile"s, (int) qsv::profile_h264_e::high },
      },
      {},  // HDR-specific options
      {
        // YUV444 SDR-specific options
        { "profile"s, (int) qsv::profile_h264_e::high_444p },
      },
      {},  // YUV444 HDR-specific options
      {
        // Fallback options
        { "low_power"s, 0 },  // Some old/low-end Intel GPUs don't support low power encoding
      },
      "h264_qsv"s,
    },
    PARALLEL_ENCODING | CBR_WITH_VBR | RELAXED_COMPLIANCE | NO_RC_BUF_LIMIT | YUV444_SUPPORT
  };

  encoder_t amdvce {
    "amdvce"sv,
    std::make_unique<encoder_platform_formats_amf>(
      platf::mem_type_e::dxgi,
      platf::pix_fmt_e::nv12, platf::pix_fmt_e::p010,
      platf::pix_fmt_e::unknown, platf::pix_fmt_e::unknown),
    {
      {},  // Common options (handled by AMF directly)
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "av1_amf"s,
    },
    {
      {},
      {},
      {},
      {},
      {},
      {},
      "hevc_amf"s,
    },
    {
      {},
      {},
      {},
      {},
      {},
      {},
      "h264_amf"s,
    },
    PARALLEL_ENCODING | REF_FRAMES_INVALIDATION
  };

  // NOTE: The legacy FFmpeg-based AMF encoder (encoder_t amdvce_legacy) was
  // removed. The native AMF path (`amdvce`, src/amf/amf_d3d11.cpp) is strictly
  // superior (HDR, RFI, dynamic bitrate without reaching into FFmpeg internals)
  // and was already the preferred entry. Keeping the legacy path required the
  // fragile AMFEncoderContext_Partial reflection over libavcodec's amfenc.h
  // private struct, which would silently break on any FFmpeg ABI change.
#endif

  encoder_t software {
    "software"sv,
    std::make_unique<encoder_platform_formats_avcodec>(
      AV_HWDEVICE_TYPE_NONE, AV_HWDEVICE_TYPE_NONE,
      AV_PIX_FMT_NONE,
      AV_PIX_FMT_YUV420P, AV_PIX_FMT_YUV420P10,
      AV_PIX_FMT_YUV444P, AV_PIX_FMT_YUV444P10,
      nullptr),
    {
      // libsvtav1 takes different presets than libx264/libx265.
      // We set an infinite GOP length, use a low delay prediction structure,
      // force I frames to be key frames, and set max bitrate to default to work
      // around a FFmpeg bug with CBR mode.
      {
        { "svtav1-params"s, "keyint=-1:pred-struct=1:force-key-frames=1:mbr=0"s },
        { "preset"s, &config::video.sw.svtav1_preset },
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options

#ifdef ENABLE_BROKEN_AV1_ENCODER
           // Due to bugs preventing on-demand IDR frames from working and very poor
           // real-time encoding performance, we do not enable libsvtav1 by default.
           // It is only suitable for testing AV1 until the IDR frame issue is fixed.
      "libsvtav1"s,
#else
      {},
#endif
    },
    {
      // x265's Info SEI is so long that it causes the IDR picture data to be
      // kicked to the 2nd packet in the frame, breaking Moonlight's parsing logic.
      // It also looks like gop_size isn't passed on to x265, so we have to set
      // 'keyint=-1' in the parameters ourselves.
      {
        { "forced-idr"s, 1 },
        { "x265-params"s, "info=0:keyint=-1"s },
        { "preset"s, &config::video.sw.sw_preset },
        { "tune"s, &config::video.sw.sw_tune },
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "libx265"s,
    },
    {
      // Common options
      {
        { "preset"s, &config::video.sw.sw_preset },
        { "tune"s, &config::video.sw.sw_tune },
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "libx264"s,
    },
    H264_ONLY | PARALLEL_ENCODING | ALWAYS_REPROBE | YUV444_SUPPORT
  };

#ifdef __linux__
  encoder_t vaapi {
    "vaapi"sv,
    std::make_unique<encoder_platform_formats_avcodec>(
      AV_HWDEVICE_TYPE_VAAPI, AV_HWDEVICE_TYPE_NONE,
      AV_PIX_FMT_VAAPI,
      AV_PIX_FMT_NV12, AV_PIX_FMT_P010,
      AV_PIX_FMT_NONE, AV_PIX_FMT_NONE,
      vaapi_init_avcodec_hardware_input_buffer),
    {
      // Common options
      {
        { "async_depth"s, 1 },
        { "idr_interval"s, std::numeric_limits<int>::max() },
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "av1_vaapi"s,
    },
    {
      // Common options
      {
        { "async_depth"s, 1 },
        { "sei"s, 0 },
        { "idr_interval"s, std::numeric_limits<int>::max() },
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "hevc_vaapi"s,
    },
    {
      // Common options
      {
        { "async_depth"s, 1 },
        { "sei"s, 0 },
        { "idr_interval"s, std::numeric_limits<int>::max() },
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "h264_vaapi"s,
    },
    // RC buffer size will be set in platform code if supported
    LIMITED_GOP_SIZE | PARALLEL_ENCODING | NO_RC_BUF_LIMIT
  };
#endif

#ifdef __APPLE__
  encoder_t videotoolbox {
    "videotoolbox"sv,
    std::make_unique<encoder_platform_formats_avcodec>(
      AV_HWDEVICE_TYPE_VIDEOTOOLBOX, AV_HWDEVICE_TYPE_NONE,
      AV_PIX_FMT_VIDEOTOOLBOX,
      AV_PIX_FMT_NV12, AV_PIX_FMT_P010,
      AV_PIX_FMT_NONE, AV_PIX_FMT_NONE,
      vt_init_avcodec_hardware_input_buffer),
    {
      // Common options
      {
        { "allow_sw"s, &config::video.vt.vt_allow_sw },
        { "require_sw"s, &config::video.vt.vt_require_sw },
        { "realtime"s, &config::video.vt.vt_realtime },
        { "prio_speed"s, 1 },
        { "max_ref_frames"s, 1 },
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "av1_videotoolbox"s,
    },
    {
      // Common options
      {
        { "allow_sw"s, &config::video.vt.vt_allow_sw },
        { "require_sw"s, &config::video.vt.vt_require_sw },
        { "realtime"s, &config::video.vt.vt_realtime },
        { "prio_speed"s, 1 },
        { "max_ref_frames"s, 1 },
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "hevc_videotoolbox"s,
    },
    {
      // Common options
      {
        { "allow_sw"s, &config::video.vt.vt_allow_sw },
        { "require_sw"s, &config::video.vt.vt_require_sw },
        { "realtime"s, &config::video.vt.vt_realtime },
        { "prio_speed"s, 1 },
        { "max_ref_frames"s, 1 },
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {
        // Fallback options
        { "flags"s, "-low_delay" },
      },
      "h264_videotoolbox"s,
    },
    DEFAULT
  };
#endif

  // Vulkan encoder - cross-platform (Windows and Linux)
#if !defined(__APPLE__)
  encoder_t vulkan {
    "vulkan"sv,
    std::make_unique<encoder_platform_formats_avcodec>(
      AV_HWDEVICE_TYPE_VULKAN, AV_HWDEVICE_TYPE_NONE,
      AV_PIX_FMT_VULKAN,
      AV_PIX_FMT_NV12, AV_PIX_FMT_P010,
      AV_PIX_FMT_NONE, AV_PIX_FMT_NONE,
      vulkan_init_avcodec_hardware_input_buffer),
    {
      // Common options for AV1
      {
        { "forced_idr"s, 1 },
        { "async_depth"s, 1 },
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "av1_vulkan"s,
    },
    {
      // Common options for HEVC (if supported)
      {
        { "forced_idr"s, 1 },
        { "async_depth"s, 1 },
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "hevc_vulkan"s,
    },
    {
      // Common options for H.264 (if supported)
      {
        { "forced_idr"s, 1 },
        { "async_depth"s, 1 },
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "h264_vulkan"s,
    },
    PARALLEL_ENCODING
  };
#endif

  static const std::vector<encoder_t *> encoders {
#ifndef __APPLE__
    &nvenc,
    &vulkan,  // Vulkan encoder (cross-platform)
#endif
#ifdef _WIN32
    &quicksync,
    &amdvce,
#endif
#ifdef __linux__
    &vaapi,
#endif
#ifdef __APPLE__
    &videotoolbox,
#endif
    &software
  };

  // The encoder the sessions use: an immutable snapshot published by probe_encoders, never reset to null (src/encoder_snapshot.h).
  static encoder_snapshot::slot_t<encoder_t> chosen_encoder_slot;
  // The fingerprint of the last probe that succeeded; a launch whose fingerprint matches reuses the snapshot instead of probing again.
  static encoder_snapshot::memo_t probe_memo;
  // False after a probe failed: the previous snapshot stays for running sessions, but the status API reports no working encoder.
  static std::atomic<bool> encoder_status_valid { false };

  static std::shared_ptr<const encoder_t>
  current_encoder() {
    return chosen_encoder_slot.get();
  }
  int active_hevc_mode;
  int active_av1_mode;
  bool last_encoder_probe_supported_ref_frames_invalidation = false;
  std::array<bool, 3> last_encoder_probe_supported_yuv444_for_codec = {};
  probe_result_t last_encoder_probe_result {
    probe_error_e::none,
    "Encoder probe succeeded.",
    {}
  };

  std::string
  active_encoder_name() {
    const auto encoder = encoder_status_valid.load(std::memory_order_acquire) ? current_encoder() : nullptr;
    return encoder ? std::string { encoder->name } : std::string {};
  }

  std::uint32_t
  dynamic_hdr_encoder_caps(const config_t &config) {
    if (config.dynamicRange == 0 || (config.videoFormat != 1 && config.videoFormat != 2)) {
      return 0;
    }
    const auto encoder = current_encoder();
    if (!encoder || !encoder->codec_from_config(config)[encoder_t::DYNAMIC_RANGE]) {
      return 0;
    }

    // Only the native paths currently own the dynamic metadata bitstream
    // writers. FFmpeg AVFrame side data alone does not guarantee serialization.
    const auto *platform = encoder->platform_formats.get();
    if (!dynamic_cast<const encoder_platform_formats_nvenc *>(platform) &&
        !dynamic_cast<const encoder_platform_formats_amf *>(platform)) {
      return 0;
    }
    if (config.videoFormat == 2) {
      return hdr::DYNAMIC_HDR_CAPS_HDR10_PLUS;
    }
    const auto dv_caps = config.chromaSamplingType == 0 ?
      hdr::DYNAMIC_HDR_CAPS_DOLBY_VISION_81 | hdr::DYNAMIC_HDR_CAPS_DOLBY_VISION_84 : 0u;
    return hdr::DYNAMIC_HDR_CAPS_HDR10_PLUS | hdr::DYNAMIC_HDR_CAPS_VIVID_PQ |
           hdr::DYNAMIC_HDR_CAPS_VIVID_HLG | dv_caps;
  }

  std::string
  session_encoder_name() {
    const auto encoder = current_encoder();
    return encoder ? std::string { encoder->name } : std::string {};
  }

  std::string
  resolve_capture_display(const config_t &config) {
#ifdef _WIN32
    if (config.pin_display) {
      // Inactive CCD paths can retain a GDI name since reassigned to a physical monitor.
      const auto paths = display_device::w_utils::query_display_config(display_device::w_utils::ACTIVE_ONLY_DEVICES);
      if (!paths) return {};
      const auto path = display_device::w_utils::get_active_path(config.display_name, paths->paths);
      return path ? display_device::w_utils::get_display_name(*path) : std::string {};
    }
#endif
    return display_device::get_display_name(config.display_name);
  }

  void
  reset_display(std::shared_ptr<platf::display_t> &disp, const platf::mem_type_e &type, const std::string &display_name, const config_t &config) {
#ifdef _WIN32
    // Windows captures DXGI textures and system memory only (platf::display): another memory type, such as the Vulkan encoder's, answers at once and would
    // only wait through the two tries below (two sleeps of 200 ms in every encoder probe).
    if (type != platf::mem_type_e::dxgi && type != platf::mem_type_e::system) {
      disp.reset();
      return;
    }
#endif
    // We try this twice, in case we still get an error on reinitialization
    for (int x = 0; x < 2; ++x) {
      disp.reset();
      disp = platf::display(type, display_name, config);
      if (disp && config.pin_display &&
          (display_name.empty() || disp->captured_display_name() != display_name || resolve_capture_display(config) != display_name)) {
        BOOST_LOG(error) << "Privacy screen capture did not open the prepared virtual display";
        disp.reset();
      }
      if (disp) {
        BOOST_LOG(debug) << "[reset_display] 成功重置显示器: " << display_name;
        break;
      }
      BOOST_LOG(debug) << "[reset_display] 显示器创建失败 (尝试 " << (x + 1) << "/2): " << display_name;
      // The capture code depends on us to sleep between failures
      std::this_thread::sleep_for(200ms);
    }
  }

  /**
   * @brief Update the list of display names before or during a stream.
   * @details This will attempt to keep `current_display_index` pointing at the same display.
   * @param dev_type The encoder device type used for display lookup.
   * @param display_names The list of display names to repopulate.
   * @param current_display_index The current display index or -1 if not yet known.
   */
  std::string
  logical_capture_target(const std::string &name) {
#ifdef _WIN32
    const auto devices = display_device::enum_available_devices();
    for (const auto &[id, device] : devices) {
      if (device.display_name == name && device.friendly_name == ZAKO_NAME) return VDD_NAME;
    }
#endif
    return name;
  }

  void
  refresh_displays(platf::mem_type_e dev_type, std::vector<std::string> &display_names, int &current_display_index) {
    // It is possible that the output display name may be empty even if it wasn't before (device disconnected)
    const auto output_name { display_device::get_display_name(config::video.output_name) };
    std::string current_display_name;

    // If we have a current display index, let's start with that
    if (current_display_index >= 0 && current_display_index < display_names.size()) {
      current_display_name = display_names.at(current_display_index);
    }

    // Refresh the display names
    auto old_display_names = std::move(display_names);
    display_names = platf::display_names(dev_type);

    // If we now have no displays, let's put the old display array back and fail
    if (display_names.empty() && !old_display_names.empty()) {
      BOOST_LOG(error) << "No displays were found after reenumeration!"sv;
      display_names = std::move(old_display_names);
      return;
    }
    else if (display_names.empty()) {
      display_names.emplace_back(output_name);
    }

    // We now have a new display name list, so reset the index back to 0
    current_display_index = 0;

    // If we had a name previously, let's try to find it in the new list
    if (!current_display_name.empty()) {
      for (int x = 0; x < display_names.size(); ++x) {
        if (display_names[x] == current_display_name) {
          current_display_index = x;
          return;
        }
      }

      // The old display was removed, so we'll start back at the first display again
      BOOST_LOG(warning) << "Previous active display ["sv << current_display_name << "] is no longer present"sv;
    }
    else {
      for (int x = 0; x < display_names.size(); ++x) {
        if (display_names[x] == output_name) {
          current_display_index = x;
          return;
        }
      }
    }
  }

  void
  publish_capture_target(const config_t &config, const platf::display_t &disp) {
    if (config.capture_target) {
      config.capture_target->set(disp.captured_display_name());
    }
  }

  void
  captureThread(
    std::shared_ptr<safe::queue_t<capture_ctx_t>> capture_ctx_queue,
    sync_util::sync_t<std::weak_ptr<platf::display_t>> &display_wp,
    safe::signal_t &reinit_event,
    std::atomic_bool &force_system_capture,
    sync_util::sync_t<pyrowave::capture_policy_t> &capture_policy,
    const encoder_t &encoder) {
    std::vector<capture_ctx_t> capture_ctxs;

    auto fg = util::fail_guard([&]() {
      capture_ctx_queue->stop();

      // Stop all sessions listening to this thread
      for (auto &capture_ctx : capture_ctxs) {
        capture_ctx.images->stop();
      }
      for (auto &capture_ctx : capture_ctx_queue->unsafe()) {
        capture_ctx.images->stop();
      }
    });

    auto switch_display_event = mail::man->event<int>(mail::switch_display);
    auto active_display_event = mail::man->event<std::string>(mail::active_display);

    // Wait for the initial capture context or a request to stop the queue
    auto initial_capture_ctx = capture_ctx_queue->pop();
    if (!initial_capture_ctx) {
      return;
    }
    capture_ctxs.emplace_back(std::move(*initial_capture_ctx));

    auto reset_capture_display = [&](std::shared_ptr<platf::display_t> &display,
                                   const std::string &name, const config_t &client_config) {
      bool system_capture;
      {
        auto lock = capture_policy.lock();
        system_capture = capture_policy->system_capture();
      }
      auto capture_config = client_config;
      if (system_capture) {
        capture_config.capture_backend_override = "ddx";
      }
      reset_display(display, system_capture ? platf::mem_type_e::system : encoder.platform_formats->dev_type,
        name, capture_config);
#ifdef _WIN32
      if (!display && !system_capture &&
          client_config.videoFormat == static_cast<int>(LI_PYROWAVE_VIDEO_FORMAT) &&
          client_config.dynamicRange == 0 &&
          client_config.pre_encode_filter == platf::pre_encode_filter_e::none) {
        {
          auto lock = capture_policy.lock();
          if (!capture_policy->request_system_capture()) {
            return;
          }
        }
        capture_config.capture_backend_override = "ddx";
        reset_display(display, platf::mem_type_e::system, name, capture_config);
      }
#endif
    };

    // Get all the monitor names now, rather than at boot, to
    // get the most up-to-date list available monitors
    std::vector<std::string> display_names;
    int display_p = -1;
    refresh_displays(encoder.platform_formats->dev_type, display_names, display_p);

    // A virtual target is a logical alias, not a transient device identifier.
    std::string target_display_name;
    auto config = capture_ctxs.front().config;
    std::string logical_display_name = config.display_name;
    while (capture_ctx_queue->running() && capture_ctxs.front().images->running()) {
      bool require_target = false;
#ifdef _WIN32
      require_target = config.pin_display || config.display_name == VDD_NAME;
#endif
      auto resolved = resolve_capture_display(config);
      if (resolved.empty() && !require_target) resolved = config.display_name;
      auto selected = streaming::select_recovery_display(display_names, resolved, display_names[display_p], require_target);
      if (selected) {
        target_display_name = *selected;
        logical_display_name = require_target ? config.display_name : target_display_name;
        display_p = static_cast<int>(std::find(display_names.begin(), display_names.end(), target_display_name) - display_names.begin());
        break;
      }
      std::this_thread::sleep_for(100ms);
      refresh_displays(encoder.platform_formats->dev_type, display_names, display_p);
    }
    if (!capture_ctx_queue->running() || !capture_ctxs.front().images->running()) return;

    std::shared_ptr<platf::display_t> disp;
    reset_capture_display(disp, target_display_name, config);
    if (!disp) {
      return;
    }
    publish_capture_target(config, *disp);
    active_display_event->raise(target_display_name);
    display_wp = disp;

    constexpr auto capture_buffer_size = 12;
    std::list<std::shared_ptr<platf::img_t>> imgs(capture_buffer_size);
    std::shared_ptr<platf::img_t> latest_captured_img;

    auto append_pending_capture_contexts = [&](const std::shared_ptr<platf::img_t> &initial_img = {}) -> bool {
      while (capture_ctx_queue->peek()) {
        auto capture_ctx = capture_ctx_queue->pop();
        if (!capture_ctx) {
          return false;
        }

        // 同一个捕获线程中的会话共享当前显示器。手动切换显示器后加入的会话
        // 必须继承当前目标，避免后续重新初始化跳回它启动时选择的显示器。
        capture_ctx->config.display_name = logical_display_name;
        publish_capture_target(capture_ctx->config, *disp);
        if (initial_img) {
          // 锁屏或静态桌面可能长时间没有新的 Desktop Duplication 帧。
          // 新会话必须先取得当前画面，不能一直编码初始化用的黑色占位帧。
          capture_ctx->images->raise(captured_frame_t {
            .image = initial_img,
            .is_replay = true,
          });
        }
        BOOST_LOG(debug) << "Attached streaming session to shared capture display ["sv << target_display_name
                         << "], reused latest frame: "sv << (initial_img ? "yes"sv : "no"sv);
        capture_ctxs.emplace_back(std::move(*capture_ctx));
      }

      return true;
    };

    std::vector<std::optional<std::chrono::steady_clock::time_point>> imgs_used_timestamps;
    const std::chrono::seconds trim_timeot = 3s;
    auto trim_imgs = [&]() {
      // count allocated and used within current pool
      size_t allocated_count = 0;
      size_t used_count = 0;
      for (const auto &img : imgs) {
        if (img) {
          allocated_count += 1;
          if (img.use_count() > 1) {
            used_count += 1;
          }
        }
      }

      // remember the timestamp of currently used count
      const auto now = std::chrono::steady_clock::now();
      if (imgs_used_timestamps.size() <= used_count) {
        imgs_used_timestamps.resize(used_count + 1);
      }
      imgs_used_timestamps[used_count] = now;

      // decide whether to trim allocated unused above the currently used count
      // based on last used timestamp and universal timeout
      size_t trim_target = used_count;
      for (size_t i = used_count; i < imgs_used_timestamps.size(); i++) {
        if (imgs_used_timestamps[i] && now - *imgs_used_timestamps[i] < trim_timeot) {
          trim_target = i;
        }
      }

      // trim allocated unused above the newly decided trim target
      if (allocated_count > trim_target) {
        size_t to_trim = allocated_count - trim_target;
        // prioritize trimming least recently used
        for (auto it = imgs.rbegin(); it != imgs.rend(); it++) {
          auto &img = *it;
          if (img && img.use_count() == 1) {
            img.reset();
            to_trim -= 1;
            if (to_trim == 0) break;
          }
        }
        // forget timestamps that no longer relevant
        imgs_used_timestamps.resize(trim_target + 1);
      }
    };

    auto pull_free_image_callback = [&](std::shared_ptr<platf::img_t> &img_out) -> bool {
      img_out.reset();
      while (capture_ctx_queue->running()) {
        // pick first allocated but unused
        for (auto it = imgs.begin(); it != imgs.end(); it++) {
          if (*it && it->use_count() == 1) {
            img_out = *it;
            if (it != imgs.begin()) {
              // move image to the front of the list to prioritize its reusal
              imgs.erase(it);
              imgs.push_front(img_out);
            }
            break;
          }
        }
        // otherwise pick first unallocated
        if (!img_out) {
          for (auto it = imgs.begin(); it != imgs.end(); it++) {
            if (!*it) {
              // allocate image
              *it = disp->alloc_img();
              img_out = *it;
              if (it != imgs.begin()) {
                // move image to the front of the list to prioritize its reusal
                imgs.erase(it);
                imgs.push_front(img_out);
              }
              break;
            }
          }
        }
        if (img_out) {
          // trim allocated but unused portion of the pool based on timeouts
          trim_imgs();
          img_out->frame_timestamp.reset();
          img_out->pipeline_trace.reset();
          return true;
        }
        else {
          // sleep and retry if image pool is full
          std::this_thread::sleep_for(1ms);
        }
      }
      return false;
    };

    // Capture takes place on this thread
    platf::adjust_thread_priority(platf::thread_priority_e::critical);

    while (capture_ctx_queue->running()) {
      bool artificial_reinit = false;

      auto push_captured_image_callback = [&](std::shared_ptr<platf::img_t> &&img, bool frame_captured) -> bool {
        KITTY_WHILE_LOOP(auto capture_ctx = std::begin(capture_ctxs), capture_ctx != std::end(capture_ctxs), {
          if (!capture_ctx->images->running()) {
            capture_ctx = capture_ctxs.erase(capture_ctx);

            continue;
          }
          ++capture_ctx;
        })

        if (!capture_ctx_queue->running()) {
          return false;
        }

        if (force_system_capture.load(std::memory_order_acquire)) {
          artificial_reinit = true;
          return false;
        }

        // 先接入新会话，再分发本次真实画面。若本次只是捕获超时，则给新会话
        // 补发上一张真实画面，保证它与现有会话看到同一个活动显示器内容。
        if (!append_pending_capture_contexts(frame_captured ? std::shared_ptr<platf::img_t> {} : latest_captured_img)) {
          return false;
        }

        if (frame_captured) {
          latest_captured_img = img;
          for (auto &capture_ctx : capture_ctxs) {
            if (perf::frame_rate_collection_epoch()) {
              perf::record_capture_frame(capture_ctx.config.perf_session_id, disp->frame_rate_source());
            }
            capture_ctx.images->raise(captured_frame_t {
              .image = img,
            });
          }
        }

        if (switch_display_event->peek()) {
          artificial_reinit = true;
          return false;
        }

        return true;
      };

      auto status = disp->capture(push_captured_image_callback, pull_free_image_callback, &display_cursor);

      if (artificial_reinit && status != platf::capture_e::error) {
        status = platf::capture_e::reinit;

        artificial_reinit = false;
      }

      switch (status) {
        case platf::capture_e::reinit: {
          reinit_event.raise(true);

          // Some classes of images contain references to the display --> display won't delete unless img is deleted
          latest_captured_img.reset();
          for (auto &img : imgs) {
            img.reset();
          }

          // display_wp is modified in this thread only
          // Wait for the other shared_ptr's of display to be destroyed.
          // New displays will only be created in this thread.
          while (display_wp->use_count() != 1) {
            // Free images that weren't consumed by the encoders. These can reference the display and prevent
            // the ref count from reaching 1. We do this here rather than on the encoder thread to avoid race
            // conditions where the encoding loop might free a good frame after reinitializing if we capture
            // a new frame here before the encoder has finished reinitializing.
            KITTY_WHILE_LOOP(auto capture_ctx = std::begin(capture_ctxs), capture_ctx != std::end(capture_ctxs), {
              if (!capture_ctx->images->running()) {
                capture_ctx = capture_ctxs.erase(capture_ctx);
                continue;
              }

              while (capture_ctx->images->peek()) {
                capture_ctx->images->pop();
              }

              ++capture_ctx;
            });

            std::this_thread::sleep_for(20ms);
          }

          // 等待旧显示器释放期间，最后一个旧会话可能退出，同时新会话已经加入队列。
          // 先接入新上下文；若仍无会话则安全结束捕获线程，不能访问空容器的 front()。
          if (!append_pending_capture_contexts() || capture_ctxs.empty()) {
            return;
          }

          while (capture_ctx_queue->running()) {
            std::erase_if(capture_ctxs, [](const auto &ctx) { return !ctx.images->running(); });
            if (capture_ctxs.empty()) return;
            // Release the display before reenumerating displays, since some capture backends
            // only support a single display session per device/application.
            disp.reset();

            refresh_displays(encoder.platform_formats->dev_type, display_names, display_p);

            bool user_switched = false;
            auto &config = capture_ctxs.front().config;
            if (switch_display_event->peek()) {
              user_switched = streaming::apply_display_switch(*switch_display_event->pop(), display_names.size(), config.pin_display, display_p);
            }

            bool require_target = false;
#ifdef _WIN32
            require_target = config.pin_display || (!user_switched && config.display_name == VDD_NAME);
#endif
            auto resolved = user_switched ? std::string {} : resolve_capture_display(config);
            if (resolved.empty() && !require_target && !user_switched) resolved = config.display_name;
            const auto selected = streaming::select_recovery_display(display_names, resolved, display_names[display_p], require_target);
            if (!selected) {
              std::this_thread::sleep_for(100ms);
              continue;
            }
            target_display_name = *selected;
            display_p = static_cast<int>(std::find(display_names.begin(), display_names.end(), target_display_name) - display_names.begin());

            if (user_switched) {
              logical_display_name = logical_capture_target(target_display_name);
              for (auto &capture_ctx : capture_ctxs) {
                capture_ctx.config.display_name = logical_display_name;
              }
            }

            reset_capture_display(disp, target_display_name, config);
            if (disp) {
              for (auto &capture_ctx : capture_ctxs) {
                publish_capture_target(capture_ctx.config, *disp);
              }
              active_display_event->raise(target_display_name);
              break;
            }
          }
          if (!disp) {
            return;
          }

          display_wp = disp;

          force_system_capture.store(false, std::memory_order_release);

          reinit_event.reset();
          continue;
        }
        case platf::capture_e::error:
        case platf::capture_e::ok:
        case platf::capture_e::timeout:
        case platf::capture_e::interrupted:
          return;
        default:
          BOOST_LOG(error) << "Unrecognized capture status ["sv << (int) status << ']';
          return;
      }
    }
  }

  /**
   * @brief Update HDR Vivid and HDR10+ side data before encoding a frame.
   *
   * HDR Vivid receives its GB/T 46269.1-2025 content-domain statistics after
   * the recommended 32-frame mean. HDR10+ keeps its independent EMA path.
   *
   * @param frame The AVFrame with pre-allocated dynamic HDR side data
   * @param hdr10plus_stats Temporally-smoothed HDR10+ luminance statistics
   * @param vivid_metadata Filtered HDR Vivid statistics in normalized PQ space
   * @param max_display_luminance Mapped client display peak luminance in nits
   */
  /**
   * @brief Fill the HDR10+ fields that do not depend on the frame's analysis.
   * @details The per-frame values (maxscl, average, percentile distribution,
   *          targeted display luminance) are written by
   *          update_hdr_dynamic_metadata() from real statistics; this only
   *          establishes the window, ellipse and tone-mapping defaults the
   *          metadata standard leaves fixed for a single full-frame window.
   */
  void
  init_hdr10plus_side_data(AVDynamicHDRPlus &hdr10plus, int width, int height, uint16_t target_display_peak_nits) {
    hdr10plus.itu_t_t35_country_code = 0xB5;  // USA
    hdr10plus.application_version = hdr_metadata::hdr10plus_application_version;
    hdr10plus.num_windows = 1;  // Single processing window covering the frame

    auto &params = hdr10plus.params[0];
    params.window_upper_left_corner_x = av_make_q(0, 1);
    params.window_upper_left_corner_y = av_make_q(0, 1);
    params.window_lower_right_corner_x = av_make_q(1, 1);
    params.window_lower_right_corner_y = av_make_q(1, 1);

    params.center_of_ellipse_x = static_cast<uint16_t>(width / 2);
    params.center_of_ellipse_y = static_cast<uint16_t>(height / 2);
    params.rotation_angle = 0;
    params.semimajor_axis_internal_ellipse = static_cast<uint16_t>(width / 2);
    params.semimajor_axis_external_ellipse = static_cast<uint16_t>(width / 2);
    params.semiminor_axis_external_ellipse = static_cast<uint16_t>(height / 2);
    params.overlap_process_option = AV_HDR_PLUS_OVERLAP_PROCESS_WEIGHTED_AVERAGING;

    // No percentiles until real statistics arrive; the per-frame update sets the
    // distribution along with maxscl and average_maxrgb.
    params.num_distribution_maxrgb_percentiles = 0;
    params.fraction_bright_pixels = av_make_q(0, 1);

    params.tone_mapping_flag = 0;
    params.knee_point_x = av_make_q(0, 1);
    params.knee_point_y = av_make_q(0, 1);
    params.num_bezier_curve_anchors = 0;

    hdr10plus.targeted_system_display_maximum_luminance = av_make_q(target_display_peak_nits, 1);
    hdr10plus.targeted_system_display_actual_peak_luminance_flag = 0;
    hdr10plus.mastering_display_actual_peak_luminance_flag = 0;
  }

  void
  update_hdr_dynamic_metadata(
    AVFrame *frame,
    const platf::hdr_frame_luminance_stats_t &hdr10plus_stats,
    const hdr_metadata::vivid_metadata_t &vivid_metadata,
    uint16_t max_display_luminance,
    bool attach_hdr10plus) {
    if (!frame) return;

    // Update HDR Vivid (CUVA) dynamic metadata
    auto vivid_sd = av_frame_get_side_data(frame, AV_FRAME_DATA_DYNAMIC_HDR_VIVID);
    if (vivid_sd && vivid_metadata.valid) {
      auto *vivid = reinterpret_cast<AVDynamicHDRVivid *>(vivid_sd->data);
      if (vivid && vivid->num_windows > 0) {
        auto &params = vivid->params[0];

        params.minimum_maxrgb = av_make_q(vivid_metadata.minimum_maxrgb_pq, hdr_metadata::pq_u12_den);
        params.average_maxrgb = av_make_q(vivid_metadata.average_maxrgb_pq, hdr_metadata::pq_u12_den);
        params.variance_maxrgb = av_make_q(vivid_metadata.variance_maxrgb_pq, hdr_metadata::pq_u12_den);
        params.maximum_maxrgb = av_make_q(vivid_metadata.maximum_maxrgb_pq, hdr_metadata::pq_u12_den);

        const auto target_display_pq =
          hdr_metadata::target_display_pq_u12(static_cast<float>(max_display_luminance));
        for (int i = 0; i < 2; i++) {
          params.tm_params[i].targeted_system_display_maximum_luminance =
            av_make_q(target_display_pq, hdr_metadata::pq_u12_den);
        }
      }
    }

    // Update HDR10+ dynamic metadata. The side data is attached on the first
    // frame that actually has statistics: creating it at session setup shipped
    // its fabricated "full brightness" defaults as a real SEI on every frame
    // before the first analysis - and on every frame of a session whose encoder
    // never produces statistics at all. The Windows native paths only build
    // metadata from valid statistics for the same reason.
    auto hdr10plus_sd = av_frame_get_side_data(frame, AV_FRAME_DATA_DYNAMIC_HDR_PLUS);
    if (!hdr10plus_sd && attach_hdr10plus && hdr10plus_stats.valid) {
      if (auto *added = av_dynamic_hdr_plus_create_side_data(frame)) {
        init_hdr10plus_side_data(*added, frame->width, frame->height, max_display_luminance);
        hdr10plus_sd = av_frame_get_side_data(frame, AV_FRAME_DATA_DYNAMIC_HDR_PLUS);
      }
    }

    if (hdr10plus_sd && hdr10plus_stats.valid) {
      auto *hdr10plus = reinterpret_cast<AVDynamicHDRPlus *>(hdr10plus_sd->data);
      if (hdr10plus && hdr10plus->num_windows > 0) {
        // The 99th percentile is what maxSCL reports; see hdr10plus_from_luminance().
        const auto frame_metadata = hdr_metadata::hdr10plus_from_luminance(
          hdr10plus_stats.percentile_99,
          hdr10plus_stats.avg_maxrgb,
          max_display_luminance,
          hdr10plus_stats.distribution_maxrgb);
        if (frame_metadata.valid) {
          auto &params = hdr10plus->params[0];
          const auto maxscl = av_make_q(
            frame_metadata.maxscl, hdr_metadata::hdr10plus_normalized_scale);
          params.maxscl[0] = maxscl;
          params.maxscl[1] = maxscl;
          params.maxscl[2] = maxscl;
          params.average_maxrgb = av_make_q(
            frame_metadata.average_maxrgb, hdr_metadata::hdr10plus_normalized_scale);
          hdr10plus->targeted_system_display_maximum_luminance = av_make_q(
            frame_metadata.targeted_system_display_maximum_luminance, 1);
          params.num_distribution_maxrgb_percentiles =
            static_cast<uint8_t>(hdr_metadata::hdr10plus_percentages.size());
          for (size_t i = 0; i < hdr_metadata::hdr10plus_percentages.size(); ++i) {
            params.distribution_maxrgb[i].percentage = hdr_metadata::hdr10plus_percentages[i];
            params.distribution_maxrgb[i].percentile = av_make_q(
              frame_metadata.distribution_maxrgb[i], hdr_metadata::hdr10plus_normalized_scale);
          }
        }
      }
    }
  }

  void
  apply_client_target_luminance(SS_HDR_METADATA &metadata, const config_t &client_config) {
    const auto pipeline = client_config.effective_frame_pipeline_policy();
    if (platf::postprocess_produces_hdr_output(pipeline, client_config.pre_encode_filter)) {
      // The synthetic backend has already rendered against this session's
      // fixed mastering peak. Replacing it with the client's panel peak would
      // make the signalled mastering metadata disagree with the actual pixels.
      return;
    }

    const auto &capabilities = client_config.hdr_capabilities;
    if (!capabilities.reported) {
      return;
    }

    metadata.maxDisplayLuminance = static_cast<std::uint16_t>(std::lround(capabilities.max_nits));
    // The field is uint16_t in 1/10000-nit units: clamp before the cast so a
    // client reporting min_nits >= 6.5536 cannot wrap into a bogus floor.
    metadata.minDisplayLuminance = static_cast<std::uint16_t>(std::clamp(
      static_cast<std::uint32_t>(std::lround(static_cast<double>(capabilities.min_nits) * 10000.0)),
      0u, 0xFFFFu));
  }

  bool
  synthetic_hdr_source_active(const config_t &config) {
    const auto pipeline = config.effective_frame_pipeline_policy();
    return platf::postprocess_produces_hdr_output(
      pipeline,
      config.pre_encode_filter);
  }

  bool
  get_effective_hdr_metadata(
    platf::display_t *display,
    const config_t &config,
    SS_HDR_METADATA &metadata) {
    if (!synthetic_hdr_source_active(config)) {
      return display->get_hdr_metadata(metadata);
    }

    std::memset(&metadata, 0, sizeof(metadata));
    // Synthetic HDR is mastered in Rec. 2020 with D65. Its mastering peak is
    // the same session-stable peak passed to the vendor backend, not a value
    // queried from the deliberately SDR source display.
    metadata.displayPrimaries[0].x = static_cast<std::uint16_t>(0.708f * 50000.0f);
    metadata.displayPrimaries[0].y = static_cast<std::uint16_t>(0.292f * 50000.0f);
    metadata.displayPrimaries[1].x = static_cast<std::uint16_t>(0.170f * 50000.0f);
    metadata.displayPrimaries[1].y = static_cast<std::uint16_t>(0.797f * 50000.0f);
    metadata.displayPrimaries[2].x = static_cast<std::uint16_t>(0.131f * 50000.0f);
    metadata.displayPrimaries[2].y = static_cast<std::uint16_t>(0.046f * 50000.0f);
    metadata.whitePoint.x = static_cast<std::uint16_t>(0.3127f * 50000.0f);
    metadata.whitePoint.y = static_cast<std::uint16_t>(0.3290f * 50000.0f);

    const auto peak_nits = static_cast<std::uint16_t>(std::lround(std::clamp(
      config.pre_encode_filter_config.peak_nits,
      1.0f,
      10000.0f)));
    metadata.maxDisplayLuminance = peak_nits;
    metadata.minDisplayLuminance = 1;  // 0.0001 nit units
    metadata.maxFullFrameLuminance = peak_nits;
    metadata.maxContentLightLevel = peak_nits;
    // TrueHDR's frame-average luminance is not known at session setup. Zero is
    // the HDR10 "unknown" value and avoids suggesting a full frame at MaxCLL.
    metadata.maxFrameAverageLightLevel = 0;
    return true;
  }

  int
  encode_avcodec(
    int64_t frame_nr,
    avcodec_encode_session_t &session,
    safe::mail_raw_t::queue_t<packet_t> &packets,
    std::uint64_t channel_data,
    std::optional<std::chrono::steady_clock::time_point> frame_timestamp,
    std::optional<platf::frame_pipeline_trace_t> pipeline_trace) {
    const auto submitted_frame_index = static_cast<uint64_t>(frame_nr);
    if (pipeline_trace) {
      pipeline_trace->encode_submit = std::chrono::steady_clock::now();
    }
    session.frame_timestamps.store(submitted_frame_index, frame_timestamp, std::move(pipeline_trace), session.fec_percentage());

    auto &frame = session.device->frame;
    frame->pts = frame_nr;

    auto &ctx = session.avcodec_ctx;

    // Linux hardware devices convert in the platform device, so refresh the
    // analyzer from a sampled download before the metadata block below reads
    // the statistics. Inert unless the session enabled the path.
    session.analyze_hw_frame_if_due();

    // Dolby Vision startup gate, mirroring the NVENC/AMF sessions (#1498): hold
    // submissions until the analyzer has produced metadata an RPU can be built
    // from, and ask for an IDR while waiting. Without it the first access units
    // — an IDR on every FFmpeg backend — ship without an RPU, so the client
    // falls back to static HDR10 mapping and never recovers the Dolby layer.
    // The gate must not consume frames: hold means "drop this submission", while
    // both idr and timed_out mean "submit, but as an IDR" for the transition.
    if (session.dolby_vision_.enabled()) {
      using dv_action_e = dolby_vision::rpu_injector_t::startup_action_e;
      const auto dv_action = session.dolby_vision_.prepare_frame(
        session.device->hdr_luminance_stats, std::chrono::steady_clock::now());
      if (dv_action == dv_action_e::hold) {
        return 0;
      }
      if (dv_action == dv_action_e::idr || dv_action == dv_action_e::timed_out) {
        // The stream's metadata content changes with this frame; a P frame must
        // not reference pictures from before the transition.
        frame->pict_type = AV_PICTURE_TYPE_I;
        frame->flags |= AV_FRAME_FLAG_KEY;
      }
    }

    // Update per-frame dynamic metadata. HDR10+ and HDR Vivid intentionally use
    // their own temporal models because their standards define different fields.
    std::vector<std::uint8_t> vivid_units;
    {
      auto &raw_stats = session.device->hdr_luminance_stats;
      if (raw_stats.valid) {
        const auto filtered = session.dynamic_metadata_temporal.update(
          raw_stats, session.dynamic_metadata_target_peak_nits);

        update_hdr_dynamic_metadata(
          frame,
          filtered.hdr10plus_stats,
          filtered.vivid,
          session.dynamic_metadata_target_peak_nits,
          session.hdr10plus_side_data_wanted);

        // The first usable statistics are when dynamic metadata actually starts
        // flowing; the WebUI runtime status reports that transition. Windows
        // publishes its own status from the capture path, so the helper no-ops
        // there (its hdr_mode stays "sdr").
        if (!session.hdr_status.scene_metadata_active && filtered.hdr10plus_stats.valid) {
          session.hdr_status.scene_metadata_active = true;
          session.publish_hdr_status();
        }

        // HDR Vivid cannot ride the side data: FFmpeg ships a Vivid parser but
        // no serializer, so build the registered T.35 payload here and stage it
        // for the access unit that carries this frame's pts back. The temporal
        // filtering above is shared with the side-data path, so both formats
        // stay frame-aligned. HLG stats do exist now (the analyzer walks the
        // HLG OOTF), but this software path has no Vivid startup preroll gate
        // yet, so an HLG session here splices Vivid from the first frame unlike
        // the native paths.
        if (session.vivid_splice_enabled && filtered.vivid.valid) {
          std::vector<std::uint8_t> payload;
          if (hdr_metadata::serialize_vivid_t35(filtered.vivid, payload) > 0) {
            if (!hdr_bitstream::append_t35_unit(session.vivid_codec, payload, vivid_units)) {
              vivid_units.clear();
            }
          }
        }
      }
    }

    if (!vivid_units.empty()) {
      // Bound the in-flight map: entries are consumed by pts when the encoder
      // surfaces the packet, but a dropped frame would otherwise leak one.
      constexpr std::uint64_t kMaxVividInFlight = 64;
      if (session.staged_vivid_units.size() >= kMaxVividInFlight) {
        session.staged_vivid_units.clear();
        BOOST_LOG(warning) << "HDR Vivid: staged metadata queue overflowed; dropping pending units"sv;
      }
      session.staged_vivid_units[submitted_frame_index] = std::move(vivid_units);
    }

    // send the frame to the encoder
    // Stage the RPU for this frame index before submitting; the packet that
    // surfaces below carries the same pts back and gets the NAL spliced in.
    if (session.dolby_vision_.enabled()) {
      session.dolby_vision_.stage(submitted_frame_index, session.device->hdr_luminance_stats);
    }

    auto ret = avcodec_send_frame(ctx.get(), frame);
    if (ret < 0) {
      char err_str[AV_ERROR_MAX_STRING_SIZE] { 0 };
      BOOST_LOG(error) << "Could not send a frame for encoding: "sv << av_make_error_string(err_str, AV_ERROR_MAX_STRING_SIZE, ret);

      return -1;
    }

    while (ret >= 0) {
      auto packet = std::make_unique<packet_raw_avcodec>();
      auto av_packet = packet.get()->av_packet;

      ret = avcodec_receive_packet(ctx.get(), av_packet);
      if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
        return 0;
      }
      else if (ret < 0) {
        return ret;
      }

      if (av_packet->flags & AV_PKT_FLAG_KEY) {
        BOOST_LOG(debug) << "Frame "sv << frame_nr << ": IDR Keyframe (AV_FRAME_FLAG_KEY)"sv;
      }

      // Both dynamic-metadata carriages splice into the same access unit, so
      // collect them into one buffer and grow the packet once.
      std::vector<std::uint8_t> vivid_units;
      if (session.vivid_splice_enabled && av_packet->pts >= 0) {
        if (const auto it = session.staged_vivid_units.find(static_cast<std::uint64_t>(av_packet->pts));
            it != session.staged_vivid_units.end()) {
          vivid_units = std::move(it->second);
          session.staged_vivid_units.erase(it);
        }
      }

      if ((session.dolby_vision_.enabled() || !vivid_units.empty()) && av_packet->data && av_packet->size > 0) {
        // The injectors append to the access unit; round-trip through a buffer
        // since AVPacket owns a fixed allocation API.
        std::vector<uint8_t> bitstream(av_packet->data, av_packet->data + av_packet->size);
        if (session.dolby_vision_.enabled()) {
          const bool dv_startup = session.dolby_vision_.startup_pending();
          const bool dv_injected = session.dolby_vision_.inject(av_packet->pts, bitstream);
          // The native sessions require the startup output to be an IDR that
          // carries the RPU. An FFmpeg backend that ignored the IDR request
          // cannot start a Dolby layer, so drop to the HDR10 base layer instead
          // of shipping an RPU-less stream the client would mis-handle.
          if (dv_startup && !(av_packet->flags & AV_PKT_FLAG_KEY)) {
            BOOST_LOG(warning) << "AVCodec: Dolby Vision startup output is not an IDR; using the base layer for this encoder session"sv;
            session.dolby_vision_.disable();
          }
          session.device->report_dolby_vision_output(dv_injected, session.dolby_vision_.enabled());
        }
        if (!vivid_units.empty()) {
          // copy_with_metadata() takes the units separately: the output buffer must
          // not alias the bitstream it walks, so splice into a fresh vector.
          std::vector<std::uint8_t> spliced;
          if (hdr_bitstream::copy_with_metadata(session.vivid_codec, bitstream, vivid_units, spliced)) {
            bitstream = std::move(spliced);
          }
          else {
            BOOST_LOG(debug) << "HDR Vivid: no SEI insertion point in this access unit; skipping"sv;
          }
        }
        const auto injected_size = (int) bitstream.size();
        if (injected_size != av_packet->size) {
          if (injected_size > av_packet->size &&
              av_grow_packet(av_packet, injected_size - av_packet->size) < 0) {
            BOOST_LOG(warning) << "Dynamic metadata: cannot grow the packet; skipping"sv;
          }
          else {
            memcpy(av_packet->data, bitstream.data(), injected_size);
            av_packet->size = injected_size;
          }
        }
      }

      if ((frame->flags & AV_FRAME_FLAG_KEY) && !(av_packet->flags & AV_PKT_FLAG_KEY)) {
        BOOST_LOG(error) << "Encoder did not produce IDR frame when requested!"sv;
      }

      if (session.inject) {
        auto replacements = std::make_shared<std::vector<packet_raw_t::replace_t>>();
        const auto add = [&](const auto &nalu) {
          replacements->emplace_back(
            std::string_view((const char *) nalu.old.begin(), nalu.old.size()),
            std::string_view((const char *) nalu._new.begin(), nalu._new.size()));
        };
        if (session.inject == 1) {
          add(cbs::make_sps_h264(ctx.get(), av_packet).sps);
        }
        else {
          const auto hevc = cbs::make_sps_hevc(ctx.get(), av_packet);
          add(hevc.vps);
          add(hevc.sps);
        }
        session.inject = 0;
        session.replacements = std::move(replacements);
      }

      if (av_packet && av_packet->pts >= 0) {
        const auto encoded_frame_index = static_cast<uint64_t>(av_packet->pts);
        packet->frame_timestamp = session.frame_timestamps.lookup(encoded_frame_index);
        packet->fec_percentage = session.frame_timestamps.lookup_fec(encoded_frame_index);
        auto encoded_trace = session.frame_timestamps.lookup_trace(encoded_frame_index);
        if (encoded_trace) {
          encoded_trace->packet_ready = std::chrono::steady_clock::now();
          packet->pipeline_trace = std::move(encoded_trace);
        }
      }

      if (packet->is_idr()) packet->replacements = session.replacements;
      packet->channel_data = channel_data;
      perf::record_encoded_frame(session.perf_session_id);
      packets->raise(std::move(packet));
    }

    return 0;
  }

  int
  encode_nvenc(
    int64_t frame_nr,
    nvenc_encode_session_t &session,
    safe::mail_raw_t::queue_t<packet_t> &packets,
    std::uint64_t channel_data,
    std::optional<std::chrono::steady_clock::time_point> frame_timestamp,
    std::optional<platf::frame_pipeline_trace_t> pipeline_trace) {
    const auto submitted_frame_index = static_cast<uint64_t>(frame_nr);
    if (pipeline_trace) {
      pipeline_trace->encode_submit = std::chrono::steady_clock::now();
    }
    session.track_frame_timestamp(submitted_frame_index, frame_timestamp, std::move(pipeline_trace));

    auto encoded_frame = session.encode_frame(frame_nr);
    if (encoded_frame.data.empty()) {
      // Empty data with valid frame_index means encoder needs more input (NV_ENC_ERR_NEED_MORE_INPUT).
      // This is not an error - just return success and continue with next frame.
      if (encoded_frame.frame_index == static_cast<uint64_t>(frame_nr)) {
        BOOST_LOG(debug) << "NvENC: frame " << frame_nr << " buffered, waiting for more input";
        return 0;
      }
      BOOST_LOG(error) << "NvENC returned empty packet";
      return -1;
    }

    if (frame_nr != encoded_frame.frame_index) {
      BOOST_LOG(error) << "NvENC frame index mismatch " << frame_nr << " " << encoded_frame.frame_index;
    }

    // The RPU rides with the access unit it was generated for, matched by the
    // encoder's own frame index round trip — never by callback order.
    const bool dv_startup = session.dolby_vision_.startup_pending();
    if (dv_startup && !encoded_frame.idr) {
      BOOST_LOG(error) << "NVENC: Dolby Vision startup output is not an IDR; requesting encoder recovery";
      return -1;
    }
    const bool dv_injected = session.dolby_vision_.inject(encoded_frame.frame_index, encoded_frame.data);
    if (dv_startup && !dv_injected) {
      BOOST_LOG(warning) << "NVENC: first Dolby Vision IDR has no RPU; using the base layer for this encoder session";
      session.dolby_vision_.disable();
    }
    session.report_dolby_vision_output(dv_injected);

    auto packet = std::make_unique<packet_raw_generic>(std::move(encoded_frame.data), encoded_frame.frame_index, encoded_frame.idr);
    packet->channel_data = channel_data;
    packet->after_ref_frame_invalidation = encoded_frame.after_ref_frame_invalidation;
    packet->frame_timestamp = session.resolve_frame_timestamp(encoded_frame.frame_index);
    packet->fec_percentage = session.resolve_frame_fec(encoded_frame.frame_index);
    auto encoded_trace = session.resolve_frame_trace(encoded_frame.frame_index);
    if (encoded_trace) {
      encoded_trace->packet_ready = std::chrono::steady_clock::now();
      packet->pipeline_trace = std::move(encoded_trace);
    }
    perf::record_encoded_frame(session.perf_session_id);
    packets->raise(std::move(packet));

    return 0;
  }

  int
  emit_amf_output(
    amf::amf_encoded_frame encoded_frame,
    amf_encode_session_t &session,
    safe::mail_raw_t::queue_t<packet_t> &packets,
    std::uint64_t channel_data) {
    if (encoded_frame.fatal) {
      // Encoder is in unrecoverable state (device lost or repeated failures);
      // propagate fatal so the session reinitializes instead of silently
      // producing no video (which causes the client to time out and reconnect repeatedly).
      BOOST_LOG(error) << "AMF: encoder in unrecoverable state, requesting reinit";
      return -1;
    }
    if (encoded_frame.data.empty()) {
      BOOST_LOG(error) << "AMF returned empty packet";
      return -1;
    }

    // AMF may return an older frame than the one submitted; the RPU splice
    // keys on the encoder's own output index, so pipeline lag cannot mismatch.
    const bool dv_startup = session.dolby_vision_.startup_pending();
    if (dv_startup && !encoded_frame.idr) {
      BOOST_LOG(error) << "AMF: Dolby Vision startup output is not an IDR; requesting encoder recovery";
      return -1;
    }
    const bool dv_injected = session.dolby_vision_.inject(encoded_frame.frame_index, encoded_frame.data);
    if (dv_startup && !dv_injected) {
      BOOST_LOG(warning) << "AMF: first Dolby Vision IDR has no RPU; using the base layer for this encoder session";
      session.dolby_vision_.disable();
    }
    session.report_dolby_vision_output(dv_injected);

    auto packet = std::make_unique<packet_raw_generic>(std::move(encoded_frame.data), encoded_frame.frame_index, encoded_frame.idr);
    packet->channel_data = channel_data;
    packet->after_ref_frame_invalidation = encoded_frame.after_ref_frame_invalidation;
    packet->frame_timestamp = session.resolve_frame_timestamp(encoded_frame.frame_index);
    packet->fec_percentage = session.resolve_frame_fec(encoded_frame.frame_index);
    auto encoded_trace = session.resolve_frame_trace(encoded_frame.frame_index);
    if (encoded_trace) {
      encoded_trace->packet_ready = std::chrono::steady_clock::now();
      packet->pipeline_trace = std::move(encoded_trace);
    }
    perf::record_encoded_frame(session.perf_session_id);
    packets->raise(std::move(packet));

    return 0;
  }

  int
  collect_amf_outputs(encode_session_t &session, safe::mail_raw_t::queue_t<packet_t> &packets, std::uint64_t channel_data) {
    auto amf_session = dynamic_cast<amf_encode_session_t *>(&session);
    if (!amf_session) return 0;

    // Bound each pass so control events and fresh capture are serviced even if
    // pre-analysis/multi-HW produces a batch of outputs. Never query an idle encoder.
    constexpr int max_outputs_per_pass = 32;
    for (int output = 0; output < max_outputs_per_pass && amf_session->has_pending_output(); ++output) {
      auto frame = amf_session->receive_frame();
      if (frame.fatal) return emit_amf_output(std::move(frame), *amf_session, packets, channel_data);
      if (frame.data.empty()) break;
      if (emit_amf_output(std::move(frame), *amf_session, packets, channel_data)) return -1;
    }
    return 0;
  }

  int
  encode_amf(
    int64_t frame_nr,
    amf_encode_session_t &session,
    safe::mail_raw_t::queue_t<packet_t> &packets,
    std::uint64_t channel_data,
    std::optional<std::chrono::steady_clock::time_point> frame_timestamp,
    std::optional<platf::frame_pipeline_trace_t> pipeline_trace) {
    const auto submitted_frame_index = static_cast<uint64_t>(frame_nr);
    if (pipeline_trace) {
      pipeline_trace->encode_submit = std::chrono::steady_clock::now();
    }
    session.track_frame_timestamp(submitted_frame_index, frame_timestamp, std::move(pipeline_trace));

    auto encoded_frame = session.encode_frame(frame_nr);
    if (encoded_frame.fatal) return emit_amf_output(std::move(encoded_frame), session, packets, channel_data);
    if (encoded_frame.data.empty()) {
      if (encoded_frame.frame_index != submitted_frame_index) return -1;
      BOOST_LOG(debug) << "AMF: frame " << frame_nr << " buffered, waiting for more input";
    }
    else {
      if (encoded_frame.frame_index > submitted_frame_index) {
        BOOST_LOG(error) << "AMF frame index mismatch " << frame_nr << " " << encoded_frame.frame_index;
      }
      else if (encoded_frame.frame_index < submitted_frame_index) {
        BOOST_LOG(debug) << "AMF pipeline lag: submitted " << frame_nr << ", got " << encoded_frame.frame_index;
      }
      if (emit_amf_output(std::move(encoded_frame), session, packets, channel_data)) return -1;
    }
    return collect_amf_outputs(session, packets, channel_data);
  }

  struct encoder_rebuild_context_t {
    platf::display_t &display;
    const encoder_t &encoder;
    const config_t &config;
    platf::img_t &image;
  };

  bool
  rebuild_bitrate_session(std::unique_ptr<encode_session_t> &session, const encoder_rebuild_context_t &context, int bitrate_kbps);

  bool
  apply_pending_bitrate(
    std::unique_ptr<encode_session_t> &session_ptr,
    const encoder_rebuild_context_t *rebuild_context,
    std::shared_ptr<safe::signal_t> *nr_change_event);

  int
  encode(
    int64_t frame_nr,
    std::unique_ptr<encode_session_t> &session_ptr,
    safe::mail_raw_t::queue_t<packet_t> &packets,
    std::uint64_t channel_data,
    std::optional<std::chrono::steady_clock::time_point> frame_timestamp,
    std::optional<platf::frame_pipeline_trace_t> pipeline_trace) {
    auto &session = *session_ptr;
    if (auto avcodec_session = dynamic_cast<avcodec_encode_session_t *>(&session)) {
      return encode_avcodec(frame_nr, *avcodec_session, packets, channel_data, frame_timestamp, std::move(pipeline_trace));
    }
    else if (auto nvenc_session = dynamic_cast<nvenc_encode_session_t *>(&session)) {
      return encode_nvenc(frame_nr, *nvenc_session, packets, channel_data, frame_timestamp, std::move(pipeline_trace));
    }
    else if (auto amf_session = dynamic_cast<amf_encode_session_t *>(&session)) {
      return encode_amf(frame_nr, *amf_session, packets, channel_data, frame_timestamp, std::move(pipeline_trace));
    }
#ifdef _WIN32
    else if (platf::pyrowave_windows::is_gpu_encoder_session(session)) {
      if (!pipeline_trace) pipeline_trace.emplace();
      pipeline_trace->pyrowave = true;
      return platf::pyrowave_windows::encode_gpu_frame(
        frame_nr, session, packets, channel_data, frame_timestamp, std::move(pipeline_trace));
    }
    else {
      if (!pipeline_trace) pipeline_trace.emplace();
      pipeline_trace->pyrowave = true;
      return platf::pyrowave_windows::encode_frame(
        frame_nr, session, packets, channel_data, frame_timestamp, std::move(pipeline_trace));
    }
#endif

    return -1;
  }

  std::optional<dolby_vision::session_config_t>
  dolby_vision_config_for_session(platf::display_t *disp, const config_t &client_config);

  std::unique_ptr<avcodec_encode_session_t>
  make_avcodec_encode_session(platf::display_t *disp, const encoder_t &encoder, const config_t &config, int width, int height, std::unique_ptr<platf::avcodec_encode_device_t> encode_device) {
    auto platform_formats = dynamic_cast<const encoder_platform_formats_avcodec *>(encoder.platform_formats.get());
    if (!platform_formats) {
      return nullptr;
    }

    bool hardware = platform_formats->avcodec_base_dev_type != AV_HWDEVICE_TYPE_NONE;

    auto &video_format = encoder.codec_from_config(config);
    if (!video_format[encoder_t::PASSED] || !disp->is_codec_supported(video_format.name, config)) {
      BOOST_LOG(error) << encoder.name << ": "sv << video_format.name << " mode not supported"sv;
      return nullptr;
    }

    if (config.dynamicRange && !video_format[encoder_t::DYNAMIC_RANGE]) {
      BOOST_LOG(error) << video_format.name << ": dynamic range not supported"sv;
      return nullptr;
    }

    if (config.chromaSamplingType == 1 && !video_format[encoder_t::YUV444]) {
      BOOST_LOG(error) << video_format.name << ": YUV 4:4:4 not supported"sv;
      return nullptr;
    }

    auto codec = avcodec_find_encoder_by_name(video_format.name.c_str());
    if (!codec) {
      BOOST_LOG(error) << "Couldn't open ["sv << video_format.name << ']';

      return nullptr;
    }

    auto colorspace = encode_device->colorspace;
    auto sw_fmt = (colorspace.bit_depth == 8 && config.chromaSamplingType == 0)  ? platform_formats->avcodec_pix_fmt_8bit :
                  (colorspace.bit_depth == 8 && config.chromaSamplingType == 1)  ? platform_formats->avcodec_pix_fmt_yuv444_8bit :
                  (colorspace.bit_depth == 10 && config.chromaSamplingType == 0) ? platform_formats->avcodec_pix_fmt_10bit :
                  (colorspace.bit_depth == 10 && config.chromaSamplingType == 1) ? platform_formats->avcodec_pix_fmt_yuv444_10bit :
                                                                                   AV_PIX_FMT_NONE;

    // Allow up to 1 retry to apply the set of fallback options.
    //
    // Note: If we later end up needing multiple sets of
    // fallback options, we may need to allow more retries
    // to try applying each set.
    avcodec_ctx_t ctx;
    for (int retries = 0; retries < 2; retries++) {
      ctx.reset(avcodec_alloc_context3(codec));
      ctx->width = config.width;
      ctx->height = config.height;

      // Use fractional framerate if available (for NTSC support)
      if (config.frameRateNum > 0 && config.frameRateDen > 0) {
        ctx->time_base = AVRational { config.frameRateDen, config.frameRateNum };
        ctx->framerate = AVRational { config.frameRateNum, config.frameRateDen };
        BOOST_LOG(debug) << "Using fractional framerate: " << config.frameRateNum << "/" << config.frameRateDen
                         << " (" << config.get_effective_framerate() << "fps)";
      }
      else {
        ctx->time_base = AVRational { 1, config.framerate };
        ctx->framerate = AVRational { config.framerate, 1 };
      }

      switch (config.videoFormat) {
        case 0:
          // 10-bit h264 encoding is not supported by our streaming protocol
          assert(!config.dynamicRange);
          ctx->profile = (config.chromaSamplingType == 1) ? AV_PROFILE_H264_HIGH_444_PREDICTIVE : AV_PROFILE_H264_HIGH;
          break;

        case 1:
          if (config.chromaSamplingType == 1) {
            // HEVC uses the same RExt profile for both 8 and 10 bit YUV 4:4:4 encoding
            ctx->profile = AV_PROFILE_HEVC_REXT;
          }
          else {
            ctx->profile = config.dynamicRange ? AV_PROFILE_HEVC_MAIN_10 : AV_PROFILE_HEVC_MAIN;
          }
          break;

        case 2:
          // AV1 supports both 8 and 10 bit encoding with the same Main profile
          // but YUV 4:4:4 sampling requires High profile
          ctx->profile = (config.chromaSamplingType == 1) ? AV_PROFILE_AV1_HIGH : AV_PROFILE_AV1_MAIN;
          break;
      }

      // B-frames delay decoder output, so never use them
      ctx->max_b_frames = 0;

      // Use an infinite GOP length since I-frames are generated on demand
      ctx->gop_size = encoder.flags & LIMITED_GOP_SIZE ?
                        std::numeric_limits<std::int16_t>::max() :
                        std::numeric_limits<int>::max();

      ctx->keyint_min = std::numeric_limits<int>::max();

      // Some client decoders have limits on the number of reference frames
      if (config.numRefFrames) {
        if (video_format[encoder_t::REF_FRAMES_RESTRICT]) {
          ctx->refs = config.numRefFrames;
        }
        else {
          BOOST_LOG(warning) << "Client requested reference frame limit, but encoder doesn't support it!"sv;
        }
      }

      // We forcefully reset the flags to avoid clash on reuse of AVCodecContext
      ctx->flags = 0;
      ctx->flags |= AV_CODEC_FLAG_CLOSED_GOP | AV_CODEC_FLAG_LOW_DELAY;

      ctx->flags2 |= AV_CODEC_FLAG2_FAST;

      auto avcodec_colorspace = avcodec_colorspace_from_sunshine_colorspace(colorspace);

      ctx->color_range = avcodec_colorspace.range;
      ctx->color_primaries = avcodec_colorspace.primaries;
      ctx->color_trc = avcodec_colorspace.transfer_function;
      ctx->colorspace = avcodec_colorspace.matrix;

      // Used by cbs::make_sps_hevc
      ctx->sw_pix_fmt = sw_fmt;

      if (hardware) {
        avcodec_buffer_t encoding_stream_context;

        ctx->pix_fmt = platform_formats->avcodec_dev_pix_fmt;

        // Create the base hwdevice context
        auto buf_or_error = platform_formats->init_avcodec_hardware_input_buffer(encode_device.get());
        if (buf_or_error.has_right()) {
          return nullptr;
        }
        encoding_stream_context = std::move(buf_or_error.left());

        // If this encoder requires derivation from the base, derive the desired type
        if (platform_formats->avcodec_derived_dev_type != AV_HWDEVICE_TYPE_NONE) {
          avcodec_buffer_t derived_context;

          // Allow the hwdevice to prepare for this type of context to be derived
          if (encode_device->prepare_to_derive_context(platform_formats->avcodec_derived_dev_type)) {
            return nullptr;
          }

          auto err = av_hwdevice_ctx_create_derived(&derived_context, platform_formats->avcodec_derived_dev_type, encoding_stream_context.get(), 0);
          if (err) {
            char err_str[AV_ERROR_MAX_STRING_SIZE] { 0 };
            BOOST_LOG(error) << "Failed to derive device context: "sv << av_make_error_string(err_str, AV_ERROR_MAX_STRING_SIZE, err);

            return nullptr;
          }

          encoding_stream_context = std::move(derived_context);
        }

        // Initialize avcodec hardware frames
        {
          avcodec_buffer_t frame_ref { av_hwframe_ctx_alloc(encoding_stream_context.get()) };

          auto frame_ctx = (AVHWFramesContext *) frame_ref->data;
          frame_ctx->format = ctx->pix_fmt;
          frame_ctx->sw_format = sw_fmt;
          frame_ctx->height = ctx->height;
          frame_ctx->width = ctx->width;
          frame_ctx->initial_pool_size = 0;

          // Allow the hwdevice to modify hwframe context parameters
          encode_device->init_hwframes(frame_ctx);

          if (auto err = av_hwframe_ctx_init(frame_ref.get()); err < 0) {
            return nullptr;
          }

          ctx->hw_frames_ctx = av_buffer_ref(frame_ref.get());
        }

        ctx->slices = config.slicesPerFrame;
      }
      else /* software */ {
        ctx->pix_fmt = sw_fmt;

        // Clients will request for the fewest slices per frame to get the
        // most efficient encode, but we may want to provide more slices than
        // requested to ensure we have enough parallelism for good performance.
        ctx->slices = std::max(config.slicesPerFrame, config::video.min_threads);
      }

      if (encoder.flags & SINGLE_SLICE_ONLY) {
        ctx->slices = 1;
      }

      ctx->thread_type = FF_THREAD_SLICE;
      ctx->thread_count = ctx->slices;

      AVDictionary *options { nullptr };
      auto handle_option = [&options, &config](const encoder_t::option_t &option) {
        std::visit(
          util::overloaded {
            [&](int v) {
              av_dict_set_int(&options, option.name.c_str(), v, 0);
            },
            [&](int *v) {
              av_dict_set_int(&options, option.name.c_str(), *v, 0);
            },
            [&](std::optional<int> *v) {
              if (*v) {
                av_dict_set_int(&options, option.name.c_str(), **v, 0);
              }
            },
            [&](const std::function<int()> &v) {
              av_dict_set_int(&options, option.name.c_str(), v(), 0);
            },
            [&](const std::string &v) {
              av_dict_set(&options, option.name.c_str(), v.c_str(), 0);
            },
            [&](std::string *v) {
              if (!v->empty()) {
                av_dict_set(&options, option.name.c_str(), v->c_str(), 0);
              }
            },
            [&](const std::function<const std::string(const config_t &cfg)> &v) {
              av_dict_set(&options, option.name.c_str(), v(config).c_str(), 0);
            } },
          option.value);
      };

      // Apply common options, then format-specific overrides
      for (auto &option : video_format.common_options) {
        handle_option(option);
      }
      for (auto &option : (config.dynamicRange ? video_format.hdr_options : video_format.sdr_options)) {
        handle_option(option);
      }
      if (config.chromaSamplingType == 1) {
        for (auto &option : (config.dynamicRange ? video_format.hdr444_options : video_format.sdr444_options)) {
          handle_option(option);
        }
      }
      if (retries > 0) {
        for (auto &option : video_format.fallback_options) {
          handle_option(option);
        }
      }

      auto bitrate = config.bitrate * 1000;
      BOOST_LOG(info) << "Streaming bitrate is " << bitrate;
      ctx->rc_max_rate = bitrate;
      ctx->bit_rate = bitrate;

      if (encoder.flags & CBR_WITH_VBR) {
        // Ensure rc_max_bitrate != bit_rate to force VBR mode
        ctx->bit_rate--;
      }
      else {
        ctx->rc_min_rate = bitrate;
      }

      if (encoder.flags & RELAXED_COMPLIANCE) {
        ctx->strict_std_compliance = FF_COMPLIANCE_UNOFFICIAL;
      }

      if (!(encoder.flags & NO_RC_BUF_LIMIT)) {
        // Use effective framerate for VBV buffer calculation (supports NTSC fractional framerates)
        double effective_fps = config.get_effective_framerate();

        if (!hardware && (ctx->slices > 1 || config.videoFormat == 1)) {
          // Use a larger rc_buffer_size for software encoding when slices are enabled,
          // because libx264 can severely degrade quality if the buffer is too small.
          // libx265 encounters this issue more frequently, so always scale the
          // buffer by 1.5x for software HEVC encoding.
          ctx->rc_buffer_size = static_cast<int>(bitrate / (effective_fps * 10 / 15));
        }
        else {
          ctx->rc_buffer_size = static_cast<int>(bitrate / effective_fps);

#ifndef __APPLE__
          if (encoder.name == "nvenc" && config::video.nv_legacy.vbv_percentage_increase > 0) {
            ctx->rc_buffer_size += ctx->rc_buffer_size * config::video.nv_legacy.vbv_percentage_increase / 100;
          }
#endif
        }
      }

      // Allow the encoding device a final opportunity to set/unset or override any options
      encode_device->init_codec_options(ctx.get(), &options);

      if (auto status = avcodec_open2(ctx.get(), codec, &options)) {
        char err_str[AV_ERROR_MAX_STRING_SIZE] { 0 };

        if (!video_format.fallback_options.empty() && retries == 0) {
          BOOST_LOG(info)
            << "Retrying with fallback configuration options for ["sv << video_format.name << "] after error: "sv
            << av_make_error_string(err_str, AV_ERROR_MAX_STRING_SIZE, status);

          continue;
        }
        else {
          BOOST_LOG(error)
            << "Could not open codec ["sv
            << video_format.name << "]: "sv
            << av_make_error_string(err_str, AV_ERROR_MAX_STRING_SIZE, status);

          return nullptr;
        }
      }

      // Successfully opened the codec
      break;
    }

    avcodec_frame_t frame { av_frame_alloc() };
    frame->format = ctx->pix_fmt;
    frame->width = ctx->width;
    frame->height = ctx->height;
    frame->color_range = ctx->color_range;
    frame->color_primaries = ctx->color_primaries;
    frame->color_trc = ctx->color_trc;
    frame->colorspace = ctx->colorspace;
    frame->chroma_location = ctx->chroma_sample_location;

    uint16_t dynamic_metadata_target_peak_nits = 1000;

    // Attach HDR metadata to the AVFrame
    // Both PQ (ST 2084) and HLG (ARIB STD-B67) can carry HDR metadata.
    // PQ uses absolute luminance and requires static metadata (MDCV, CLL).
    // HLG uses scene-referred relative luminance but benefits from HDR Vivid (CUVA)
    // dynamic metadata for enhanced tone mapping on capable displays, where the
    // codec defines a carriage for it.
    if (colorspace_is_hdr(colorspace)) {
      // Single source of truth for which dynamic formats this transfer function allows
      // and this codec can actually carry, shared with the native NVENC path so the two
      // cannot drift apart.
      const auto dynamic_hdr_formats = hdr_metadata::negotiated_formats_for(
        colorspace,
        config.videoFormat,
        config.dynamic_hdr_format,
        config.dynamic_hdr_additional_payloads);

      SS_HDR_METADATA hdr_metadata;
      bool has_metadata = get_effective_hdr_metadata(disp, config, hdr_metadata);

      if (has_metadata) {
        apply_client_target_luminance(hdr_metadata, config);
        dynamic_metadata_target_peak_nits = hdr_metadata::resolve_target_display_luminance(
          config.hdr_capabilities.reported,
          config.hdr_capabilities.max_nits,
          hdr_metadata.maxDisplayLuminance);
        // Attach static HDR metadata (Mastering Display Color Volume + Content Light Level)
        // Required for PQ, optional but beneficial for HLG with HDR Vivid
        auto mdm = av_mastering_display_metadata_create_side_data(frame.get());

        mdm->display_primaries[0][0] = av_make_q(hdr_metadata.displayPrimaries[0].x, 50000);
        mdm->display_primaries[0][1] = av_make_q(hdr_metadata.displayPrimaries[0].y, 50000);
        mdm->display_primaries[1][0] = av_make_q(hdr_metadata.displayPrimaries[1].x, 50000);
        mdm->display_primaries[1][1] = av_make_q(hdr_metadata.displayPrimaries[1].y, 50000);
        mdm->display_primaries[2][0] = av_make_q(hdr_metadata.displayPrimaries[2].x, 50000);
        mdm->display_primaries[2][1] = av_make_q(hdr_metadata.displayPrimaries[2].y, 50000);

        mdm->white_point[0] = av_make_q(hdr_metadata.whitePoint.x, 50000);
        mdm->white_point[1] = av_make_q(hdr_metadata.whitePoint.y, 50000);

        mdm->min_luminance = av_make_q(hdr_metadata.minDisplayLuminance, 10000);
        mdm->max_luminance = av_make_q(hdr_metadata.maxDisplayLuminance, 1);

        mdm->has_luminance = hdr_metadata.maxDisplayLuminance != 0 ? 1 : 0;
        mdm->has_primaries = hdr_metadata.displayPrimaries[0].x != 0 ? 1 : 0;

        if (hdr_metadata.maxContentLightLevel != 0 || hdr_metadata.maxFrameAverageLightLevel != 0) {
          auto clm = av_content_light_metadata_create_side_data(frame.get());

          clm->MaxCLL = hdr_metadata.maxContentLightLevel;
          clm->MaxFALL = hdr_metadata.maxFrameAverageLightLevel;
        }

        // HDR10+ dynamic metadata is attached lazily, on the first frame with
        // real analyzer output (see update_hdr_dynamic_metadata): there is
        // nothing to carry before that, and the block's placeholder values must
        // not reach the bitstream as if they were measurements.
        // HDR Vivid dynamic metadata (GB/T 46269.1-2025) - both PQ and HLG.
        //
        // FFmpeg ships a serializer for HDR10+ (av_dynamic_hdr_plus_to_t35) but has no
        // CUVA counterpart: libavcodec/dynamic_hdr_vivid.c defines only
        // ff_parse_itu_t_t35_to_dynamic_hdr_vivid, i.e. parsing for decode. So no FFmpeg
        // encoder turns AV_FRAME_DATA_DYNAMIC_HDR_VIVID into an SEI/OBU, and on the
        // avcodec path the payload is built and spliced by encode_avcodec() instead
        // (Linux only: on Windows the avcodec family stays declared Vivid-incapable
        // and the native NVENC/AMF paths hand-write the T.35 payload themselves).
        //
        // The side data is still attached and maintained: it keeps the frame's
        // declared metadata correct, and is what a future FFmpeg serializer would
        // consume. Field values are deliberately left zero-initialized rather than
        // filled with invented defaults: update_hdr_dynamic_metadata() populates them
        // from real
        // analyzer statistics once the 32-frame filter reports valid output, and a
        // fabricated "average 0.5 / maximum 1.0" frame is worse than an absent one.
        if (dynamic_hdr_formats.vivid) {
          auto vivid = av_dynamic_hdr_vivid_create_side_data(frame.get());
          if (vivid) {
            vivid->system_start_code = 0x01;
            vivid->num_windows = 0x01;  // Fixed at one for system_start_code 0x01

            auto &params = vivid->params[0];

            // Statistics mode only: no tone mapping curve, no saturation mapping.
            params.tone_mapping_mode_flag = 0;
            params.tone_mapping_param_num = 0;
            params.color_saturation_mapping_flag = 0;
            params.color_saturation_num = 0;

            const auto target_display_pq =
              hdr_metadata::target_display_pq_u12(static_cast<float>(dynamic_metadata_target_peak_nits));
            for (int i = 0; i < 2; i++) {
              auto &tm_params = params.tm_params[i];
              tm_params.targeted_system_display_maximum_luminance =
                av_make_q(target_display_pq, hdr_metadata::pq_u12_den);
              tm_params.base_enable_flag = 0;
            }

            BOOST_LOG(debug) << "Attached HDR Vivid side data to frame"
                             << (colorspace_is_hlg(colorspace) ? " (HLG mode)" : " (PQ mode)")
                             << " - note: no FFmpeg encoder serializes it yet";
          }
        }
      }
      else {
        BOOST_LOG(error) << "Couldn't get display hdr metadata when colorspace selection indicates it should have one";
      }
    }

    std::unique_ptr<platf::avcodec_encode_device_t> encode_device_final;
    // Whether this session has a producer for the luminance statistics, needed
    // for the runtime status below because the device is moved into the session.
    bool software_analysis_enabled = false;

    if (!encode_device->data) {
      auto software_encode_device = std::make_unique<avcodec_software_encode_device_t>();

      if (software_encode_device->init(width, height, frame.get(), sw_fmt, hardware)) {
        return nullptr;
      }
      software_encode_device->colorspace = colorspace;
      software_encode_device->video_format = config.videoFormat;
      const auto negotiated_dynamic = static_cast<hdr::dynamic_hdr_format_e>(config.dynamic_hdr_format);
      software_encode_device->luminance_analysis_enabled =
        hdr_luminance_transfer_analyzable(colorspace) && config::video.hdr_luminance_analysis != "off"sv &&
        (hdr_metadata::formats_for(colorspace, config.videoFormat).hdr10plus ||
         negotiated_dynamic == hdr::dynamic_hdr_format_e::dolby_vision_profile_81 ||
         negotiated_dynamic == hdr::dynamic_hdr_format_e::dolby_vision_profile_84);
      software_encode_device->hdr_luminance_analysis_available =
        hdr_luminance_transfer_analyzable(colorspace) && config::video.hdr_luminance_analysis != "off"sv;
      software_encode_device->luminance_analysis_peak_nits = static_cast<float>(dynamic_metadata_target_peak_nits);
      software_analysis_enabled = software_encode_device->luminance_analysis_enabled;

      encode_device_final = std::move(software_encode_device);
    }
    else {
      encode_device_final = std::move(encode_device);
    }

    if (encode_device_final->set_frame(frame.release(), ctx->hw_frames_ctx)) {
      return nullptr;
    }

    encode_device_final->apply_colorspace();

    // Linux hardware encode devices (VAAPI/CUDA) convert inside the platform
    // device, so the software device's CPU analyzer never sees a frame and the
    // session would ship no dynamic HDR metadata at all. Mark such a session
    // for the sampled-download producer instead (encode_avcodec ->
    // analyze_hw_frame_if_due), which is also what makes the Dolby Vision gate
    // below usable. Windows is left alone: its capture device produces the
    // statistics itself and reports the capability.
    bool hw_download_analysis = false;
#if !defined(_WIN32)
    if (encode_device_final->data &&
        !encode_device_final->hdr_luminance_analysis_available &&
        hdr_luminance_transfer_analyzable(encode_device_final->colorspace) &&
        config::video.hdr_luminance_analysis != "off"sv) {
      const auto negotiated = static_cast<hdr::dynamic_hdr_format_e>(config.dynamic_hdr_format);
      hw_download_analysis =
        hdr_metadata::formats_for(encode_device_final->colorspace, config.videoFormat).hdr10plus ||
        negotiated == hdr::dynamic_hdr_format_e::dolby_vision_profile_81 ||
        negotiated == hdr::dynamic_hdr_format_e::dolby_vision_profile_84;
      if (hw_download_analysis) {
        encode_device_final->hdr_luminance_analysis_available = true;
      }
    }
#endif

    // Dolby Vision P8.1 rides PQ; the RPU's L1 needs the luminance analyzer,
    // so a negotiated session without analysis streams an HDR10 base layer
    // only (the client decoder falls back by design). P8.4 needs HLG, which the
    // CPU analyzer now covers through its inverse OETF + OOTF branch.
    const auto negotiated_dynamic = static_cast<hdr::dynamic_hdr_format_e>(config.dynamic_hdr_format);
    const bool dv_negotiated = negotiated_dynamic == hdr::dynamic_hdr_format_e::dolby_vision_profile_81 ||
                               negotiated_dynamic == hdr::dynamic_hdr_format_e::dolby_vision_profile_84;
    // 8.1 rides PQ, 8.4 rides HLG: the RPU metadata domain is the same
    // (profile84.md Phase 0), only the required base-layer transfer differs.
    const bool dv_transfer_ok =
      (negotiated_dynamic == hdr::dynamic_hdr_format_e::dolby_vision_profile_81 &&
        colorspace_is_pq(encode_device_final->colorspace)) ||
      (negotiated_dynamic == hdr::dynamic_hdr_format_e::dolby_vision_profile_84 &&
        colorspace_is_hlg(encode_device_final->colorspace));
    const bool dv_analysis_usable = hdr_luminance_analysis_usable(encode_device_final->hdr_luminance_analysis_available);

    // HDR Vivid carriage on the avcodec path. FFmpeg ships a Vivid parser but no
    // serializer, so the CUVA T.35 payload is built in encode_avcodec() and
    // spliced into the access unit. Linux is avcodec-only, so this is what makes
    // Vivid reachable there at all; on Windows the avcodec family is deliberately
    // declared Vivid-incapable (display_vram.cpp) and Vivid rides the native
    // NVENC/AMF paths, so the behaviour there is left untouched.
#if !defined(_WIN32)
    const auto vivid_formats = hdr_metadata::formats_for(encode_device_final->colorspace, config.videoFormat);
    const auto vivid_codec = hdr_bitstream::codec_for(config.videoFormat);
#else
    const hdr_metadata::formats_t vivid_formats {};
    const std::optional<hdr_bitstream::codec_e> vivid_codec;
#endif

    auto session = std::make_unique<avcodec_encode_session_t>(
      std::move(ctx),
      std::move(encode_device_final),
      dynamic_metadata_target_peak_nits,

      // 0 ==> don't inject, 1 ==> inject for h264, 2 ==> inject for hevc
      config.videoFormat <= 1 ? (1 - (int) video_format[encoder_t::VUI_PARAMETERS]) * (1 + config.videoFormat) : 0);

    // HDR10+ carriage needs both a codec/transfer-function carriage and an
    // analyzer that can actually produce statistics. The side data is attached
    // on the first frame with valid output (see update_hdr_dynamic_metadata),
    // so a session without analysis carries no HDR10+ block at all instead of
    // one holding placeholder values.
    const bool session_analysis_usable = hdr_luminance_analysis_usable(session->device->hdr_luminance_analysis_available);
    session->hdr10plus_side_data_wanted =
      hdr_metadata::formats_for(session->device->colorspace, config.videoFormat).hdr10plus && session_analysis_usable;

    if (vivid_formats.vivid && vivid_codec) {
      session->vivid_splice_enabled = true;
      session->vivid_codec = *vivid_codec;
      BOOST_LOG(info) << "HDR Vivid dynamic metadata: CUVA T.35 will be spliced on the avcodec path"sv;
    }

    if (hw_download_analysis) {
      session->hw_analysis_enabled = true;
      BOOST_LOG(info) << "HDR luminance analysis: sampling the hardware frame (1 in 4) for dynamic metadata"sv;
    }

#if !defined(_WIN32)
    // Publish what this stream can actually carry, so the WebUI runtime HDR
    // panel (GET /api/runtime/hdr) has something truthful to show on Linux; the
    // Windows capture device registers its own pipeline. SDR sessions register
    // nothing, which leaves the endpoint with an empty pipeline list.
    if (session->device && colorspace_is_hdr(session->device->colorspace)) {
      hdr_pipeline_status_t runtime_status;
      const bool use_pq = colorspace_is_pq(session->device->colorspace);
      const bool use_hlg = colorspace_is_hlg(session->device->colorspace);
      runtime_status.hdr_mode = use_pq ? "pq" : use_hlg ? "hlg" : "sdr";
      runtime_status.analysis_mode = config::video.hdr_luminance_analysis;
      runtime_status.analysis_active =
        (use_pq || use_hlg) && (software_analysis_enabled || session->hw_analysis_enabled);
      runtime_status.scene_metadata_active = false;
      if (runtime_status.analysis_active) {
        // Same rule as Windows: report the formats the stream can carry, not
        // everything the transfer function would allow.
        if (session->hdr10plus_side_data_wanted) {
          runtime_status.metadata_formats.emplace_back("hdr10_plus");
        }
        if (session->vivid_splice_enabled) {
          runtime_status.metadata_formats.emplace_back("hdr_vivid");
        }
      }
      else if (config::video.hdr_luminance_analysis != "off"sv) {
        runtime_status.analysis_failure_reason =
          "no luminance statistics are available on this capture/encode path";
      }
      // Linux does not convert HDR with a shader: KMS capture already delivers
      // PQ/HLG, so the conversion fields stay empty and the UI hides that line.
      runtime_status.conversion_path.clear();

      session->hdr_status = std::move(runtime_status);
      session->publish_hdr_status();
    }
#endif

    if (dv_negotiated) {
      if (!dv_analysis_usable) {
        BOOST_LOG(warning) << "Dolby Vision negotiated but luminance analysis is unavailable; "
                              "streaming without RPU"sv;
      }
      else if (!dv_transfer_ok) {
        BOOST_LOG(warning) << "Dolby Vision negotiated but the base layer does not match the "
                              "negotiated profile (P8.4 needs HLG, unavailable on this capture path); "
                              "streaming without RPU"sv;
      }
      else if (const auto dv_config = dolby_vision_config_for_session(disp, config);
               !dv_config) {
        BOOST_LOG(warning) << "Dolby Vision negotiated but no usable mastering metadata; "
                              "streaming without RPU"sv;
      }
      else if (!session->dolby_vision_.configure(*dv_config)) {
        BOOST_LOG(warning) << "Dolby Vision negotiated but the RPU config is out of range; "
                              "streaming without RPU"sv;
      }
      else {
        BOOST_LOG(info) << "Dolby Vision Profile 8.1 active (mastering peak "
                        << dv_config->source_mastering_peak_nits << " nits)"sv;
      }
    }

    return session;
  }

  /**
   * The L6 the RPU carries mirrors the host display's RAW mastering metadata,
   * deliberately not run through apply_client_target_luminance(): the RPU
   * describes the content, and the client display's peak belongs to display
   * adaptation, which the terminal Dolby engine already knows (docs §3.3).
   */
  std::optional<dolby_vision::session_config_t>
  dolby_vision_config_for_session(platf::display_t *disp, const config_t &client_config) {
    SS_HDR_METADATA raw;
    if (!get_effective_hdr_metadata(disp, client_config, raw)) {
      return std::nullopt;
    }

    const auto clamp_u16 = [](uint16_t value, uint16_t low, uint16_t high) {
      return std::clamp(value, low, high);
    };

    dolby_vision::session_config_t config;
    config.source_mastering_peak_nits = clamp_u16(raw.maxDisplayLuminance, 1, 10000);
    config.mastering_min_nits_x10000 = clamp_u16(raw.minDisplayLuminance, 1, 10000);
    config.max_cll_nits = clamp_u16(raw.maxContentLightLevel, 0, 10000);
    config.max_fall_nits = clamp_u16(raw.maxFrameAverageLightLevel, 0, 10000);
    return config;
  }

  std::unique_ptr<nvenc_encode_session_t>
  make_nvenc_encode_session(platf::display_t *disp, const config_t &client_config, std::unique_ptr<platf::nvenc_encode_device_t> encode_device, bool is_probe = false) {
    if (!encode_device->init_encoder(client_config, encode_device->colorspace, is_probe)) {
      return nullptr;
    }

    // Set HDR metadata for NVENC encoder if HDR is enabled (both PQ and HLG)
    // PQ needs mastering display + content light level SEI for proper absolute luminance mapping.
    // HLG benefits from these SEI for HDR Vivid tone mapping on the decoder side.
    if (colorspace_is_hdr(encode_device->colorspace) && encode_device->nvenc) {
      SS_HDR_METADATA hdr_metadata;
      if (get_effective_hdr_metadata(disp, client_config, hdr_metadata)) {
        apply_client_target_luminance(hdr_metadata, client_config);
        nvenc::nvenc_hdr_metadata nvenc_metadata;
        // Copy display primaries (RGB order)
        for (int i = 0; i < 3; i++) {
          nvenc_metadata.displayPrimaries[i].x = hdr_metadata.displayPrimaries[i].x;
          nvenc_metadata.displayPrimaries[i].y = hdr_metadata.displayPrimaries[i].y;
        }
        nvenc_metadata.whitePoint.x = hdr_metadata.whitePoint.x;
        nvenc_metadata.whitePoint.y = hdr_metadata.whitePoint.y;
        nvenc_metadata.maxDisplayLuminance = hdr_metadata.maxDisplayLuminance;
        nvenc_metadata.minDisplayLuminance = hdr_metadata.minDisplayLuminance;
        nvenc_metadata.targetDisplayLuminance = hdr_metadata::resolve_target_display_luminance(
          client_config.hdr_capabilities.reported,
          client_config.hdr_capabilities.max_nits,
          hdr_metadata.maxDisplayLuminance);
        nvenc_metadata.maxContentLightLevel = hdr_metadata.maxContentLightLevel;
        nvenc_metadata.maxFrameAverageLightLevel = hdr_metadata.maxFrameAverageLightLevel;
        encode_device->nvenc->set_hdr_metadata(nvenc_metadata);
        BOOST_LOG(info) << "NVENC: HDR metadata set - max luminance: " << nvenc_metadata.maxDisplayLuminance
                        << " nits, mode: " << (colorspace_is_hlg(encode_device->colorspace) ? "HLG" : "PQ");
      }
    }

    // The device moves into the session; sample its gates beforehand.
    const bool dv_analysis_usable = encode_device && hdr_luminance_analysis_usable(encode_device->hdr_luminance_analysis_available);
    const auto dv_format = static_cast<hdr::dynamic_hdr_format_e>(client_config.dynamic_hdr_format);
    const bool dv_negotiated = dv_format == hdr::dynamic_hdr_format_e::dolby_vision_profile_81 ||
                               dv_format == hdr::dynamic_hdr_format_e::dolby_vision_profile_84;
    // 8.1 rides PQ, 8.4 rides HLG: the RPU metadata domain is the same
    // (profile84.md Phase 0), only the required base-layer transfer differs.
    const bool dv_transfer_ok =
      encode_device &&
      ((dv_format == hdr::dynamic_hdr_format_e::dolby_vision_profile_81 && colorspace_is_pq(encode_device->colorspace)) ||
        (dv_format == hdr::dynamic_hdr_format_e::dolby_vision_profile_84 && colorspace_is_hlg(encode_device->colorspace)));
    auto session = std::make_unique<nvenc_encode_session_t>(std::move(encode_device), client_config);

    // Contract note: a negotiated-DV session that cannot carry the RPU still
    // serves a valid HDR10-compatible HEVC base layer; the client's decoder
    // routing must tolerate RPU absence and fall back. These warnings are the
    // diagnostics for exactly that path -- do not promise the RPU here.
    if (dv_negotiated && !is_probe) {
      // Dynamic L1 is the whole point of the pipeline; without analyzer
      // output the stream would carry nothing but a static template.
      if (!dv_analysis_usable) {
        BOOST_LOG(warning) << "NVENC: Dolby Vision negotiated but luminance analysis is unavailable; "
                              "streaming without RPU"sv;
      }
      else if (!dv_transfer_ok) {
        BOOST_LOG(warning) << "NVENC: Dolby Vision negotiated but the final colorspace does not match the "
                              "negotiated profile; streaming without RPU"sv;
      }
      else if (const auto dv_config = dolby_vision_config_for_session(disp, client_config);
        !dv_config || !session->dolby_vision_.configure(*dv_config)) {
        BOOST_LOG(warning) << "NVENC: Dolby Vision negotiated but no usable mastering metadata; "
                              "streaming without RPU"sv;
      }
      else if (dv_format == hdr::dynamic_hdr_format_e::dolby_vision_profile_84) {
        BOOST_LOG(info) << "NVENC: Dolby Vision Profile 8.4 active (HLG base layer, mastering peak "
                        << dv_config->source_mastering_peak_nits << " nits)"sv;
      }
      else {
        BOOST_LOG(info) << "NVENC: Dolby Vision Profile 8.1 active (mastering peak "
                        << dv_config->source_mastering_peak_nits << " nits)"sv;
      }
    }

    return session;
  }

  std::unique_ptr<amf_encode_session_t>
  make_amf_encode_session(platf::display_t *disp, const config_t &client_config, std::unique_ptr<platf::amf_encode_device_t> encode_device, bool is_probe = false) {
    if (!encode_device->init_encoder(client_config, encode_device->colorspace, is_probe)) {
      return nullptr;
    }

    // Set HDR metadata for AMF encoder if HDR is enabled
    if (colorspace_is_hdr(encode_device->colorspace) && encode_device->amf) {
      SS_HDR_METADATA hdr_metadata;
      if (get_effective_hdr_metadata(disp, client_config, hdr_metadata)) {
        apply_client_target_luminance(hdr_metadata, client_config);
        amf::amf_hdr_metadata amf_metadata;
        for (int i = 0; i < 3; i++) {
          amf_metadata.displayPrimaries[i].x = hdr_metadata.displayPrimaries[i].x;
          amf_metadata.displayPrimaries[i].y = hdr_metadata.displayPrimaries[i].y;
        }
        amf_metadata.whitePoint.x = hdr_metadata.whitePoint.x;
        amf_metadata.whitePoint.y = hdr_metadata.whitePoint.y;
        amf_metadata.maxDisplayLuminance = hdr_metadata.maxDisplayLuminance;
        amf_metadata.minDisplayLuminance = hdr_metadata.minDisplayLuminance;
        amf_metadata.targetDisplayLuminance = hdr_metadata::resolve_target_display_luminance(
          client_config.hdr_capabilities.reported,
          client_config.hdr_capabilities.max_nits,
          hdr_metadata.maxDisplayLuminance);
        amf_metadata.maxContentLightLevel = hdr_metadata.maxContentLightLevel;
        amf_metadata.maxFrameAverageLightLevel = hdr_metadata.maxFrameAverageLightLevel;
        encode_device->amf->set_hdr_metadata(amf_metadata);
        BOOST_LOG(info) << "AMF: HDR metadata set - max luminance: " << amf_metadata.maxDisplayLuminance
                        << " nits, mode: " << (colorspace_is_hlg(encode_device->colorspace) ? "HLG" : "PQ");
      }
    }

    // The device moves into the session; sample its gates beforehand.
    const bool dv_analysis_usable = encode_device && hdr_luminance_analysis_usable(encode_device->hdr_luminance_analysis_available);
    const auto dv_format = static_cast<hdr::dynamic_hdr_format_e>(client_config.dynamic_hdr_format);
    const bool dv_negotiated = dv_format == hdr::dynamic_hdr_format_e::dolby_vision_profile_81 ||
                               dv_format == hdr::dynamic_hdr_format_e::dolby_vision_profile_84;
    // 8.1 rides PQ, 8.4 rides HLG: the RPU metadata domain is the same
    // (profile84.md Phase 0), only the required base-layer transfer differs.
    const bool dv_transfer_ok =
      encode_device &&
      ((dv_format == hdr::dynamic_hdr_format_e::dolby_vision_profile_81 && colorspace_is_pq(encode_device->colorspace)) ||
        (dv_format == hdr::dynamic_hdr_format_e::dolby_vision_profile_84 && colorspace_is_hlg(encode_device->colorspace)));
    auto session = std::make_unique<amf_encode_session_t>(std::move(encode_device), client_config);

    // Contract note: a negotiated-DV session that cannot carry the RPU still
    // serves a valid HDR10-compatible HEVC base layer; the client's decoder
    // routing must tolerate RPU absence and fall back (docs dolby_vision_
    // profile81.md SS 5.3). These warnings are the diagnostics for exactly
    // that path -- do not promise the RPU here.
    if (dv_negotiated && !is_probe) {
      if (!dv_analysis_usable) {
        BOOST_LOG(warning) << "AMF: Dolby Vision negotiated but luminance analysis is unavailable; "
                              "streaming without RPU"sv;
      }
      else if (!dv_transfer_ok) {
        BOOST_LOG(warning) << "AMF: Dolby Vision negotiated but the final colorspace does not match the "
                              "negotiated profile; streaming without RPU"sv;
      }
      else if (const auto dv_config = dolby_vision_config_for_session(disp, client_config);
        !dv_config || !session->dolby_vision_.configure(*dv_config)) {
        BOOST_LOG(warning) << "AMF: Dolby Vision negotiated but no usable mastering metadata; "
                              "streaming without RPU"sv;
      }
      else if (dv_format == hdr::dynamic_hdr_format_e::dolby_vision_profile_84) {
        BOOST_LOG(info) << "AMF: Dolby Vision Profile 8.4 active (HLG base layer, mastering peak "
                        << dv_config->source_mastering_peak_nits << " nits)"sv;
      }
      else {
        BOOST_LOG(info) << "AMF: Dolby Vision Profile 8.1 active (mastering peak "
                        << dv_config->source_mastering_peak_nits << " nits)"sv;
      }
    }

    return session;
  }

  std::unique_ptr<encode_session_t>
  make_encode_session(platf::display_t *disp, const encoder_t &encoder, const config_t &config, int width, int height, std::unique_ptr<platf::encode_device_t> encode_device, bool is_probe = false, std::optional<int> bitrate_override = {}) {
    auto effective_config = config;
    effective_config.bitrate = bitrate_override.value_or(config.bitrate_budget ? config.bitrate_budget->applied().encoder_kbps :
                                                                                 cap_initial_encoder_bitrate(config.bitrate, config::host_max_bitrate_kbps(), 0));
    std::unique_ptr<encode_session_t> session;

    if (dynamic_cast<platf::avcodec_encode_device_t *>(encode_device.get())) {
      // The avcodec path injects the Dolby Vision RPU itself (by pts, growing
      // the AVPacket) and logs the outcome of every gate - analysis
      // availability, profile/transfer match, mastering metadata - inside the
      // session's configure step. No pre-session warning is emitted here: it
      // used to claim avcodec cannot carry an RPU at all, which the P8.1
      // splice above made untrue.
      auto avcodec_encode_device = boost::dynamic_pointer_cast<platf::avcodec_encode_device_t>(std::move(encode_device));
      session = make_avcodec_encode_session(disp, encoder, effective_config, width, height, std::move(avcodec_encode_device));
    }
    else if (dynamic_cast<platf::nvenc_encode_device_t *>(encode_device.get())) {
      auto nvenc_encode_device = boost::dynamic_pointer_cast<platf::nvenc_encode_device_t>(std::move(encode_device));
      session = make_nvenc_encode_session(disp, effective_config, std::move(nvenc_encode_device), is_probe);
    }
    else if (dynamic_cast<platf::amf_encode_device_t *>(encode_device.get())) {
      auto amf_encode_device = boost::dynamic_pointer_cast<platf::amf_encode_device_t>(std::move(encode_device));
      session = make_amf_encode_session(disp, effective_config, std::move(amf_encode_device), is_probe);
    }

    if (session) {
      session->bitrate_budget = config.bitrate_budget;
      session->perf_session_id = config.perf_session_id;
    }
    return session;
  }

  /**
   * @brief Get NTSC framerate for a given integer framerate.
   * @details NTSC framerates are slightly lower than integer framerates:
   *          120 -> 119.88 (120000/1001)
   *          60 -> 59.94 (60000/1001)
   *          30 -> 29.97 (30000/1001)
   *          24 -> 23.976 (24000/1001)
   * @param fps Integer framerate
   * @param num Output numerator
   * @param den Output denominator
   * @return true if NTSC framerate is available for this fps
   */
  bool
  get_ntsc_framerate(int fps, int &num, int &den) {
    // NTSC framerate pattern: fps * 1000 / 1001
    // Only support common framerates that have NTSC equivalents
    static const int supported_fps[] = { 24, 30, 48, 60, 120, 144, 240 };
    for (int supported : supported_fps) {
      if (fps == supported) {
        num = fps * 1000;
        den = 1001;
        return true;
      }
    }
    return false;
  }

  /**
   * @brief Create encode session with NTSC framerate fallback.
   * @details If the initial framerate fails, try NTSC framerate (e.g., 120 -> 119.88fps).
   * @param disp Display device
   * @param encoder Encoder to use
   * @param config Configuration (may be modified if NTSC fallback is used)
   * @param width Frame width
   * @param height Frame height
   * @param make_encode_device_func Function to create encode device
   * @return Encode session or nullptr on failure
   */
  std::unique_ptr<encode_session_t>
  make_encode_session_with_ntsc_fallback(
    platf::display_t *disp,
    const encoder_t &encoder,
    config_t &config,
    int width,
    int height,
    std::function<std::unique_ptr<platf::encode_device_t>()> make_encode_device_func) {
    // First try with original framerate
    auto encode_device = make_encode_device_func();
    if (!encode_device) {
      return nullptr;
    }

    auto session = make_encode_session(disp, encoder, config, width, height, std::move(encode_device));
    if (session) {
      return session;
    }

    // If failed, try NTSC framerate fallback
    int ntsc_num, ntsc_den;
    if (get_ntsc_framerate(config.framerate, ntsc_num, ntsc_den)) {
      BOOST_LOG(info) << "Encoder initialization failed at " << config.framerate << "fps, "
                      << "trying NTSC framerate " << ntsc_num << "/" << ntsc_den
                      << " (" << (double) ntsc_num / ntsc_den << "fps)";

      config.frameRateNum = ntsc_num;
      config.frameRateDen = ntsc_den;

      // Create new encode device with NTSC framerate
      encode_device = make_encode_device_func();
      if (!encode_device) {
        BOOST_LOG(warning) << "Failed to create encode device with NTSC framerate";
        // Reset to integer framerate
        config.frameRateNum = 0;
        config.frameRateDen = 1;
        return nullptr;
      }

      session = make_encode_session(disp, encoder, config, width, height, std::move(encode_device));
      if (session) {
        BOOST_LOG(info) << "Successfully initialized encoder with NTSC framerate "
                        << (double) ntsc_num / ntsc_den << "fps";
        return session;
      }

      // Reset to integer framerate if NTSC also failed
      config.frameRateNum = 0;
      config.frameRateDen = 1;
      BOOST_LOG(warning) << "NTSC framerate fallback also failed";
    }

    return nullptr;
  }

  void
  encode_run(
    int &frame_nr,  // Store progress of the frame number
    safe::mail_t mail,
    captured_frame_event_t images,
    config_t &config,
    std::shared_ptr<platf::display_t> disp,
    std::unique_ptr<platf::encode_device_t> encode_device,
    safe::signal_t &reinit_event,
    const encoder_t &encoder,
    std::uint64_t channel_data,
    std::optional<safe::mail_raw_t::event_t<dynamic_param_t>> dynamic_param_events,
    std::function<std::unique_ptr<encode_session_t>()> session_factory = {},
    std::function<void()> backend_failure_handler = {}) {
    auto session = session_factory ? session_factory() :
                                     make_encode_session(disp.get(), encoder, config, disp->width, disp->height, std::move(encode_device));
    if (!session) {
      if (backend_failure_handler) {
        BOOST_LOG(warning) << "Encoder session could not be initialized; requesting backend recovery"sv;
        backend_failure_handler();
      }
      else if (config.videoFormat == static_cast<int>(LI_PYROWAVE_VIDEO_FORMAT)) {
        BOOST_LOG(error) << "PyroWave encoder session could not be initialized; ending video session"sv;
        mail->event<bool>(mail::shutdown)->raise(true);
      }
      return;
    }

    auto nr_change_event = session->nr_change_event();
    auto apply_pending_nr_change = [&nr_change_event, &session]() {
      if (nr_change_event && nr_change_event->peek()) {
        nr_change_event->pop(0ms);
        session->apply_nr_change();
      }
    };

    if (session_factory && config.bitrate_budget) {
      // PyroWave factories bypass make_encode_session; initialize their encoder
      // target from the same session budget after a backend reinitialization.
      if (!session->set_bitrate(config.bitrate_budget->applied().encoder_kbps)) return;
      session->bitrate_budget = config.bitrate_budget;
    }
    session->perf_session_id = config.perf_session_id;
    apply_pending_nr_change();

    // As a workaround for NVENC hangs and to generally speed up encoder reinit,
    // we will complete the encoder teardown in a separate thread if supported.
    // This will move expensive processing off the encoder thread to allow us
    // to restart encoding as soon as possible. For cases where the NVENC driver
    // hang occurs, this thread may probably never exit, but it will allow
    // streaming to continue without requiring a full restart of Sunshine.
    auto fail_guard = util::fail_guard([&encoder, &session] {
      if (encoder.flags & ASYNC_TEARDOWN) {
        std::thread encoder_teardown_thread { [session = std::move(session)]() mutable {
          BOOST_LOG(info) << "Starting async encoder teardown";
          session.reset();
          BOOST_LOG(info) << "Async encoder teardown complete";
        } };
        encoder_teardown_thread.detach();
      }
    });

    // Set the base minimum frame time based on client-requested target framerate or minimum_fps_target.
    // This can be temporarily reduced later if VRR input activity boost is active.
    const auto base_minimum_frame_time = minimum_frame_time_for_vrr(config.framerate, config::video.minimum_fps_target);
    if (config::video.minimum_fps_target > 0) {
      BOOST_LOG(info) << "Minimum frame time set to "sv << base_minimum_frame_time.count() << "ms, based on minimum_fps_target "sv << config::video.minimum_fps_target << " fps."sv;
    }
    else {
      BOOST_LOG(info) << "Minimum frame time set to "sv << base_minimum_frame_time.count() << "ms, based on client-requested target framerate "sv << config.framerate << "."sv;
    }

    const auto input_activity_boost_policy = make_input_activity_boost_policy({
      config::video.variable_refresh_rate,
      config::video.input_activity_boost,
      config.framerate,
      config::video.minimum_fps_target,
      config::video.input_activity_boost_fps,
      config::video.input_activity_boost_window_ms,
    });
    const auto input_activity_boost_window = std::chrono::milliseconds { config::video.input_activity_boost_window_ms };

    if (input_activity_boost_policy.useful) {
      BOOST_LOG(info) << "Input activity boost enabled: floor="sv
                      << input_activity_boost_policy.fps
                      << " fps, window="sv << config::video.input_activity_boost_window_ms << " ms"sv;
    }
    else if (input_activity_boost_policy.configured) {
      BOOST_LOG(info) << "Input activity boost configured but not enabled because it would not raise the current VRR minimum cadence."sv;
    }

    auto shutdown_event = mail->event<bool>(mail::shutdown);
    auto packets = mail::man->queue<packet_t>(mail::video_packets);
    auto idr_events = mail->event<bool>(mail::idr);
    auto invalidate_ref_frames_events = mail->event<std::pair<int64_t, int64_t>>(mail::invalidate_ref_frames);
    auto dynamic_param_events_ptr = dynamic_param_events.value_or(mail::man->event<dynamic_param_t>(mail::dynamic_param_change));
    auto input_activity_event = mail->event<std::chrono::steady_clock::time_point>(mail::input_activity);
    auto input_boost_until = std::chrono::steady_clock::time_point::min();

    auto consume_input_activity = [&]() {
      while (input_activity_event->peek()) {
        if (auto activity = input_activity_event->pop(0ms)) {
          input_boost_until = std::max(input_boost_until, *activity + input_activity_boost_window);
        }
      }
    };

    using image_pop_result_t = decltype(images->pop(0ms));
    const auto input_activity_poll_interval = std::chrono::duration<double, std::milli> { 5ms };
    const auto amf_output_poll_interval = std::chrono::duration<double, std::milli> { 1ms };
    bool amf_output_failed = false;
    auto has_amf_output = [&]() {
      auto amf_session = dynamic_cast<amf_encode_session_t *>(session.get());
      return amf_session && amf_session->has_pending_output();
    };
    auto pop_image_interruptible = [&](const std::chrono::duration<double, std::milli> &wait_time, bool allow_input_preemption) -> image_pop_result_t {
      if (!has_amf_output() && (!allow_input_preemption || wait_time <= input_activity_poll_interval)) {
        return images->pop(wait_time);
      }

      // Query time counts toward the capture wait, rather than extending the
      // repeat-frame cadence on every pass. The session may be replaced by a
      // bitrate update, so always consult the current encoder.
      const auto deadline = std::chrono::steady_clock::now() + wait_time;
      while (images->running() && !shutdown_event->peek() && !reinit_event.peek()) {
        if (collect_amf_outputs(*session, packets, channel_data)) {
          amf_output_failed = true;
          return {};
        }
        const auto remaining_wait = std::chrono::duration<double, std::milli> { deadline - std::chrono::steady_clock::now() };
        if (remaining_wait <= 0ms) return images->pop(0ms);
        auto slice_wait = remaining_wait;
        if (has_amf_output()) {
          slice_wait = std::min(slice_wait, amf_output_poll_interval);
        }
        else if (allow_input_preemption) {
          slice_wait = std::min(slice_wait, input_activity_poll_interval);
        }
        if (auto img = images->pop(slice_wait)) {
          return img;
        }

        consume_input_activity();
        if (allow_input_preemption && std::chrono::steady_clock::now() < input_boost_until) {
          return {};
        }
      }

      return {};
    };

    const auto avcodec_session = dynamic_cast<avcodec_encode_session_t *>(session.get());
    const bool needs_bitrate_rebuild = avcodec_session && !avcodec_session->supports_bitrate_update();
    std::shared_ptr<platf::img_t> current_img;
    {
      // Load a dummy image into the AVFrame to ensure we have something to encode
      // even if we timeout waiting on the first frame. Only backends requiring
      // bitrate rebuilds retain the image to prepare a replacement encoder.
      auto dummy_img = disp->alloc_img();
      if (!dummy_img || disp->dummy_img(dummy_img.get()) || session->convert(*dummy_img)) {
        if (backend_failure_handler) {
          BOOST_LOG(warning) << "Encoder rejected the initial frame; requesting backend recovery"sv;
          backend_failure_handler();
        }
        return;
      }
      if (needs_bitrate_rebuild) current_img = std::move(dummy_img);
    }

    auto last_encode_time = std::chrono::steady_clock::now();
    // A frame that takes this long is a hang worth a report (crash/crash.h); the wait for the next capture is bounded by the frame time
    crash::watched_thread_t crash_watch("video-encode", 15000);

    while (true) {
      crash::busy_scope_t crash_busy(crash_watch.slot);
      // Break out of the encoding loop if any of the following are true:
      // a) The stream is ending
      // b) Sunshine is quitting
      // c) The capture side is waiting to reinit and we've encoded at least one frame
      //
      // If we have to reinit before we have received any captured frames, we will encode
      // the blank dummy frame just to let Moonlight know that we're alive.
      if (shutdown_event->peek() || !images->running() || (reinit_event.peek() && frame_nr > 1)) {
        break;
      }

      bool requested_idr_frame = false;

      while (invalidate_ref_frames_events->peek()) {
        if (auto frames = invalidate_ref_frames_events->pop(0ms)) {
          session->invalidate_ref_frames(frames->first, frames->second);
        }
      }

      if (idr_events->peek()) {
        requested_idr_frame = true;
        idr_events->pop();
      }

      apply_pending_nr_change();

      // 处理动态参数调整
      while (dynamic_param_events_ptr->peek()) {
        if (auto param = dynamic_param_events_ptr->pop(0ms)) {
          if (param->valid && param->type == dynamic_param_type_e::BITRATE && session->bitrate_budget) {
            session->bitrate_budget->request(param->value.int_value);
            continue;
          }
          if (config.videoFormat == static_cast<int>(LI_PYROWAVE_VIDEO_FORMAT) &&
              param->type != dynamic_param_type_e::BITRATE &&
              param->type != dynamic_param_type_e::CLIENT_SDR_WHITE_NITS) {
            // PyroWave supports a bounded next-frame bitrate budget, but not
            // the other encoder reconfiguration knobs yet. Do not consume a
            // QP/FPS/VBV request and pretend it applied; reconnect so the
            // client can negotiate a backend that owns that setting.
            BOOST_LOG(warning) << "PyroWave does not support dynamic parameter type "
                               << static_cast<int>(param->type)
                               << "; ending video session for renegotiation"sv;
            shutdown_event->raise(true);
            break;
          }
          BOOST_LOG(info) << "Applying dynamic parameter change: type=" << (int) param->type;
          session->set_dynamic_param(*param);
        }
      }

      if (shutdown_event->peek()) {
        break;
      }

      std::optional<encoder_rebuild_context_t> rebuild_context;
      if (current_img) rebuild_context.emplace(*disp, encoder, config, *current_img);
      const bool session_rebuilt = apply_pending_bitrate(session, rebuild_context ? &*rebuild_context : nullptr, &nr_change_event);
      const auto preconverted_image = session_rebuilt ? current_img : std::shared_ptr<platf::img_t> {};

      if (requested_idr_frame) {
        session->request_idr_frame();
      }

      if (collect_amf_outputs(*session, packets, channel_data)) {
        if (backend_failure_handler) backend_failure_handler();
        break;
      }

      consume_input_activity();
      auto input_boost_active = input_activity_boost_policy.useful && std::chrono::steady_clock::now() < input_boost_until;
      auto effective_frame_time = effective_minimum_frame_time(
        base_minimum_frame_time,
        input_activity_boost_policy,
        input_boost_active,
        config::video.minimum_fps_target);

      std::optional<std::chrono::steady_clock::time_point> frame_timestamp;
      std::optional<platf::frame_pipeline_trace_t> pipeline_trace;
      bool has_new_frame = false;
      bool replayed_frame = false;
      bool frame_preconverted = false;

      // Encode at a minimum FPS to avoid image quality issues with static content
      // When variable_refresh_rate is enabled, only encode when we have a new frame
      if (!requested_idr_frame || images->peek()) {
        if (auto frame = pop_image_interruptible(effective_frame_time, input_activity_boost_policy.useful && !input_boost_active)) {
          auto &img = frame->image;
          frame_preconverted = preconverted_image && img == preconverted_image;
          replayed_frame = frame->is_replay;
          if (!frame->is_replay) {
            frame_timestamp = img->frame_timestamp;
            pipeline_trace = img->pipeline_trace.value_or(platf::frame_pipeline_trace_t {});
            if (!pipeline_trace->capture_ready) {
              pipeline_trace->capture_ready = frame_timestamp;
            }
            pipeline_trace->convert_begin = std::chrono::steady_clock::now();
          }
          if (!frame_preconverted && session->convert(*img)) {
            BOOST_LOG(error) << "Could not convert image"sv;
            if (backend_failure_handler) {
              backend_failure_handler();
            }
            // Don't exit permanently — break to let the outer reinit loop handle recovery
            break;
          }
          if (needs_bitrate_rebuild) current_img = img;
          if (pipeline_trace) {
            pipeline_trace->convert_end = std::chrono::steady_clock::now();
          }
          has_new_frame = true;
        }
        else if (!images->running()) {
          break;
        }
      }

      if (amf_output_failed) {
        if (backend_failure_handler) backend_failure_handler();
        break;
      }
      if (shutdown_event->peek() || (reinit_event.peek() && frame_nr > 1)) break;

      consume_input_activity();
      input_boost_active = input_activity_boost_policy.useful && std::chrono::steady_clock::now() < input_boost_until;

      // While streaming check to see if the mouse is present and enable Mouse Keys to force the cursor to appear.
      // Run this BEFORE the VRR early-continue so a KVM switch on a static screen still recovers the cursor
      // even when no new frame would be encoded.
      platf::enable_mouse_keys();

      // If variable refresh rate is enabled, skip encoding when no new frame is available
      // This allows the stream framerate to match the render framerate for VRR support
      // However, if minimum_fps_target is set, or input activity boost is active, we still encode
      // to maintain a temporary minimum FPS floor for better visual input feedback.
      // The first frame of the session and a repeat after vrr_idle_keepalive of silence are never skipped: with nothing
      // moving on the display the client would otherwise receive no video packet at all and give up.
      if (vrr_may_skip_encode(
            config::video.variable_refresh_rate,
            has_new_frame,
            requested_idr_frame,
            config::video.minimum_fps_target,
            input_boost_active,
            static_cast<std::uint64_t>(frame_nr - 1),
            std::chrono::steady_clock::now() - last_encode_time)) {
        continue;
      }

      if (encode(frame_nr++, session, packets, channel_data, frame_timestamp, std::move(pipeline_trace))) {
        BOOST_LOG(error) << "Could not encode video packet"sv;
        if (backend_failure_handler) {
          backend_failure_handler();
        }
        // Don't exit permanently — break to let the outer reinit loop handle recovery
        break;
      }

      session->request_normal_frame();
      last_encode_time = std::chrono::steady_clock::now();
      perf::record_encode_submission(config.perf_session_id, !has_new_frame || replayed_frame);
    }
  }

  input::touch_port_t
  make_port(platf::display_t *display, const config_t &config) {
#ifdef _WIN32
    const auto display_global_offset_x = display->global_offset_x;
    const auto display_global_offset_y = display->global_offset_y;
#else
    const auto display_global_offset_x = display->offset_x;
    const auto display_global_offset_y = display->offset_y;
#endif
    float wd = display->width;
    float hd = display->height;

    float wt = config.width;
    float ht = config.height;

    auto scalar = std::fminf(wt / wd, ht / hd);

    auto w2 = scalar * wd;
    auto h2 = scalar * hd;

    auto offsetX = (config.width - w2) * 0.5f;
    auto offsetY = (config.height - h2) * 0.5f;

    return input::touch_port_t {
      {
        display->offset_x,
        display->offset_y,
        config.width,
        config.height,
      },
      display->env_width,
      display->env_height,
      display->width,
      display->height,
      display_global_offset_x,
      display_global_offset_y,
      offsetX,
      offsetY,
      1.0f / scalar,
    };
  }

  /**
   * @brief Disable the pre-encode filter when the opened display cannot satisfy
   *        its preconditions, keeping the wire signal consistent with the pixels
   *        actually produced. HDR sources allow signal-preserving NR but cannot
   *        feed an SDR-to-HDR filter. Unsupported capture paths bypass all filters.
   */
  void
  strip_unusable_pre_encode_filter(platf::display_t &disp, config_t &config) {
    if (config.pre_encode_filter == platf::pre_encode_filter_e::none) {
      return;
    }
    if (!disp.supports_pre_encode_filter()) {
      BOOST_LOG(warning) << "Pre-encode filter is not supported by this capture/encode path; disabling image enhancement for this session"sv;
    }
    else if (disp.is_hdr() && config.pre_encode_filter != platf::pre_encode_filter_e::external_neural_enhancement) {
      BOOST_LOG(warning) << "Source display is already in HDR mode (source_display_not_sdr); disabling RTX HDR for this session"sv;
    }
    else {
      return;
    }
    config.pre_encode_filter = platf::pre_encode_filter_e::none;
    config.frame_pipeline_policy = platf::resolve_frame_pipeline_policy(config.dynamicRange, false);
    config.frame_pipeline_policy_resolved = true;
  }

  std::unique_ptr<platf::encode_device_t>
  make_encode_device(platf::display_t &disp, const encoder_t &encoder, const config_t &config) {
    std::unique_ptr<platf::encode_device_t> result;

    auto colorspace = colorspace_from_client_config(config, disp.is_hdr());

    platf::pix_fmt_e pix_fmt;
    if (config.chromaSamplingType == 1) {
      // YUV 4:4:4
      if (!(encoder.flags & YUV444_SUPPORT)) {
        // Encoder can't support YUV 4:4:4 regardless of hardware capabilities
        return {};
      }
      pix_fmt = (colorspace.bit_depth == 10) ?
                  encoder.platform_formats->pix_fmt_yuv444_10bit :
                  encoder.platform_formats->pix_fmt_yuv444_8bit;
    }
    else {
      // YUV 4:2:0
      pix_fmt = (colorspace.bit_depth == 10) ?
                  encoder.platform_formats->pix_fmt_10bit :
                  encoder.platform_formats->pix_fmt_8bit;
    }

    {
      auto encoder_name = encoder.codec_from_config(config).name;

      auto color_coding = colorspace.colorspace == colorspace_e::bt2020    ? "HDR (Rec. 2020 + SMPTE 2084 PQ)" :
                          colorspace.colorspace == colorspace_e::bt2020hlg ? "HDR (Rec. 2020 + HLG)" :
                          colorspace.colorspace == colorspace_e::rec601    ? "SDR (Rec. 601)" :
                          colorspace.colorspace == colorspace_e::rec709    ? "SDR (Rec. 709)" :
                          colorspace.colorspace == colorspace_e::bt2020sdr ? "SDR (Rec. 2020)" :
                                                                             "unknown";

      BOOST_LOG(info) << "Creating encoder " << logging::bracket(encoder_name)
                      << ", Color coding: " << color_coding
                      << ", Color depth: " << colorspace.bit_depth << "-bit"
                      << ", Color range: " << (colorspace.full_range ? "JPEG" : "MPEG");
    }

    if (dynamic_cast<const encoder_platform_formats_avcodec *>(encoder.platform_formats.get())) {
      result = disp.make_avcodec_encode_device(pix_fmt, config);
    }
    else if (dynamic_cast<const encoder_platform_formats_nvenc *>(encoder.platform_formats.get())) {
      result = disp.make_nvenc_encode_device(pix_fmt, config);
    }
    else if (dynamic_cast<const encoder_platform_formats_amf *>(encoder.platform_formats.get())) {
      result = disp.make_amf_encode_device(pix_fmt, config);
    }

    if (result) {
      result->colorspace = colorspace;
      result->video_format = config.videoFormat;
    }

    return result;
  }

  bool
  rebuild_bitrate_session(std::unique_ptr<encode_session_t> &session, const encoder_rebuild_context_t &context, int bitrate_kbps) {
    auto device = make_encode_device(context.display, context.encoder, context.config);
    if (!device) return false;
    auto replacement = make_encode_session(&context.display, context.encoder, context.config,
      context.display.width, context.display.height, std::move(device), false, bitrate_kbps);
    // Prepare the current image before replacing the working encoder. A failed
    // rebuild leaves both the old encoder and its FEC allowance intact.
    if (!replacement) return false;
    replacement->apply_nr_change();
    if (replacement->convert(context.image)) return false;
    replacement->request_idr_frame();
    session = std::move(replacement);
    return true;
  }

  bool
  apply_pending_bitrate(
    std::unique_ptr<encode_session_t> &session_ptr,
    const encoder_rebuild_context_t *rebuild_context,
    std::shared_ptr<safe::signal_t> *nr_change_event) {
    const auto budget = session_ptr->bitrate_budget;
    if (!budget) return false;

    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch())
                       .count();
    const auto next = budget->pending(now);
    if (!next) return false;

    auto avcodec_session = dynamic_cast<avcodec_encode_session_t *>(session_ptr.get());
    const bool needs_rebuild = avcodec_session && !avcodec_session->supports_bitrate_update();
    bool rebuilt = false;
    const bool applied = next->encoder_kbps == budget->applied().encoder_kbps ||
                         (needs_rebuild ? rebuild_context && (rebuilt = rebuild_bitrate_session(session_ptr, *rebuild_context, next->encoder_kbps)) :
                                          session_ptr->set_bitrate(next->encoder_kbps));
    if (!applied) {
      BOOST_LOG(warning) << "Encoder rejected bitrate allocation; retaining previous FEC allowance";
      return false;
    }

    if (rebuilt && nr_change_event) {
      *nr_change_event = session_ptr->nr_change_event();
    }
    budget->commit(*next);
    BOOST_LOG(info) << "Applied video budget: total=" << next->total_kbps
                    << " Kbps, encoder=" << next->encoder_kbps << " Kbps, FEC=" << next->fec_percentage << '%';
    return rebuilt;
  }

  std::optional<sync_session_t>
  make_synced_session(platf::display_t *disp, const encoder_t &encoder, platf::img_t &img, sync_session_ctx_t &ctx) {
    sync_session_t encode_session;

    encode_session.ctx = &ctx;

    // absolute mouse coordinates require that the dimensions of the screen are known
    ctx.touch_port_events->raise(make_port(disp, ctx.config));

    // Create encode device with NTSC framerate fallback support
    strip_unusable_pre_encode_filter(*disp, ctx.config);
    auto make_encode_device_func = [&]() {
      return make_encode_device(*disp, encoder, ctx.config);
    };

    auto session = make_encode_session_with_ntsc_fallback(
      disp, encoder, ctx.config, img.width, img.height, make_encode_device_func);
    if (!session) {
      return std::nullopt;
    }
    encode_session.nr_change_event = session->nr_change_event();

    // The encode colorspace is fully determined by the client config and the
    // display's HDR state — building a throwaway encode device here used to
    // spin up a whole encoder pipeline (including a CUDA interop context for
    // 4:4:4) just to read that value back.
    const auto colorspace = colorspace_from_client_config(ctx.config, disp->is_hdr());

    // Update client with our current HDR display state
    hdr_info_t hdr_info = std::make_unique<hdr_info_raw_t>(false);
    if (colorspace_is_hdr(colorspace)) {
      if (get_effective_hdr_metadata(disp, ctx.config, hdr_info->metadata)) {
        hdr_info->enabled = true;
      }
      else {
        BOOST_LOG(error) << "Couldn't get display hdr metadata when colorspace selection indicates it should have one";
      }
    }
    ctx.hdr_events->raise(std::move(hdr_info));

    // Load the initial image to prepare for encoding
    if (encode_session.nr_change_event && encode_session.nr_change_event->peek()) {
      encode_session.nr_change_event->pop(0ms);
    }
    session->apply_nr_change();
    if (session->convert(img)) {
      BOOST_LOG(error) << "Could not convert initial image"sv;
      return std::nullopt;
    }

    encode_session.session = std::move(session);

    return encode_session;
  }

  encode_e
  encode_run_sync(
    std::vector<std::unique_ptr<sync_session_ctx_t>> &synced_session_ctxs,
    encode_session_ctx_queue_t &encode_session_ctx_queue,
    std::vector<std::string> &display_names,
    int &display_p) {
    const auto encoder_hold = current_encoder();
    if (!encoder_hold) {
      BOOST_LOG(error) << "No encoder has been chosen, the synchronous encode loop is not started"sv;
      return encode_e::error;
    }
    const auto &encoder = *encoder_hold;

    std::shared_ptr<platf::display_t> disp;

    auto switch_display_event = mail::man->event<int>(mail::switch_display);
    auto active_display_event = mail::man->event<std::string>(mail::active_display);
    std::string active_logical_display_name;

    if (synced_session_ctxs.empty()) {
      auto ctx = encode_session_ctx_queue.pop();
      if (!ctx) {
        return encode_e::ok;
      }

      synced_session_ctxs.emplace_back(std::make_unique<sync_session_ctx_t>(std::move(*ctx)));
    }

    while (encode_session_ctx_queue.running()) {
      while (encode_session_ctx_queue.peek()) {
        auto pending = encode_session_ctx_queue.pop();
        if (!pending) break;
        pending->config.display_name = streaming::recovery_session_target(synced_session_ctxs, pending->config.display_name, [](const auto &ctx) { return ctx.shutdown_event->peek(); }, [](const auto &ctx) { return ctx.config.display_name; });
        synced_session_ctxs.emplace_back(std::make_unique<sync_session_ctx_t>(std::move(*pending)));
      }
      if (!streaming::retain_active_recovery_sessions(synced_session_ctxs, [](auto &ctx) { return ctx.shutdown_event->peek(); }, [](auto &ctx) { ctx.join_event->raise(true); })) return encode_e::ok;
      // Refresh display names since a display removal might have caused the reinitialization
      refresh_displays(encoder.platform_formats->dev_type, display_names, display_p);

      // Process any pending display switch with the new list of displays
      bool user_switched = false;
      auto &config = synced_session_ctxs.front()->config;
      if (switch_display_event->peek()) {
        user_switched = streaming::apply_display_switch(*switch_display_event->pop(), display_names.size(), config.pin_display, display_p);
      }

      bool require_target = false;
#ifdef _WIN32
      require_target = config.pin_display || (!user_switched && config.display_name == VDD_NAME);
#endif
      auto resolved = user_switched ? std::string {} : resolve_capture_display(config);
      if (resolved.empty() && !require_target && !user_switched) resolved = config.display_name;
      const auto selected = streaming::select_recovery_display(display_names, resolved, display_names[display_p], require_target);
      if (!selected) {
        std::this_thread::sleep_for(100ms);
        continue;
      }
      std::string target_display_name = *selected;
      display_p = static_cast<int>(std::find(display_names.begin(), display_names.end(), target_display_name) - display_names.begin());

      if (user_switched) {
        for (auto &ctx : synced_session_ctxs) {
          ctx->config.display_name = logical_capture_target(target_display_name);
        }
      }

      // reset_display() will sleep between retries
      reset_display(disp, encoder.platform_formats->dev_type, target_display_name, config);
      if (disp) {
        active_logical_display_name = user_switched ? config.display_name : (require_target ? config.display_name : target_display_name);
        for (auto &ctx : synced_session_ctxs) {
          publish_capture_target(ctx->config, *disp);
        }
        active_display_event->raise(target_display_name);
        break;
      }
    }

    if (!disp) {
      return encode_e::error;
    }

    auto img = disp->alloc_img();
    if (!img || disp->dummy_img(img.get())) {
      return encode_e::error;
    }

    std::vector<sync_session_t> synced_sessions;
    for (auto &ctx : synced_session_ctxs) {
      auto synced_session = make_synced_session(disp.get(), encoder, *img, *ctx);
      if (!synced_session) {
        return encode_e::error;
      }

      synced_sessions.emplace_back(std::move(*synced_session));
    }

    auto ec = platf::capture_e::ok;
    while (encode_session_ctx_queue.running()) {
      auto push_captured_image_callback = [&](std::shared_ptr<platf::img_t> &&img, bool frame_captured) -> bool {
        while (encode_session_ctx_queue.peek()) {
          auto encode_session_ctx = encode_session_ctx_queue.pop();
          if (!encode_session_ctx) {
            return false;
          }

          // Synchronous sessions share the display opened above. Keep the
          // active target in newly joined contexts so the next reinit does not
          // restore their stale launch-time display selection.
          encode_session_ctx->config.display_name = active_logical_display_name;
          publish_capture_target(encode_session_ctx->config, *disp);
          synced_session_ctxs.emplace_back(std::make_unique<sync_session_ctx_t>(std::move(*encode_session_ctx)));

          auto encode_session = make_synced_session(disp.get(), encoder, *img, *synced_session_ctxs.back());
          if (!encode_session) {
            ec = platf::capture_e::error;
            return false;
          }

          synced_sessions.emplace_back(std::move(*encode_session));
        }

        KITTY_WHILE_LOOP(auto pos = std::begin(synced_sessions), pos != std::end(synced_sessions), {
          auto ctx = pos->ctx;
          if (ctx->shutdown_event->peek()) {
            // Let waiting thread know it can delete shutdown_event
            ctx->join_event->raise(true);

            pos = synced_sessions.erase(pos);
            synced_session_ctxs.erase(std::find_if(std::begin(synced_session_ctxs), std::end(synced_session_ctxs), [&ctx_p = ctx](auto &ctx) {
              return ctx.get() == ctx_p;
            }));

            if (synced_sessions.empty()) {
              return false;
            }

            continue;
          }

          if (ctx->idr_events->peek()) {
            pos->session->request_idr_frame();
            ctx->idr_events->pop();
          }

          bool nr_change_pending = false;
          if (pos->nr_change_event && pos->nr_change_event->peek()) {
            pos->nr_change_event->pop(0ms);
            pos->session->apply_nr_change();
            nr_change_pending = true;
          }

          std::optional<encoder_rebuild_context_t> rebuild_context;
          if (img) rebuild_context.emplace(*disp, encoder, ctx->config, *img);
          const bool session_rebuilt = apply_pending_bitrate(pos->session, rebuild_context ? &*rebuild_context : nullptr, &pos->nr_change_event);
          const bool frame_preconverted = session_rebuilt && img;

          std::optional<std::chrono::steady_clock::time_point> frame_timestamp;
          std::optional<platf::frame_pipeline_trace_t> pipeline_trace;
          if (img) {
            frame_timestamp = img->frame_timestamp;
          }

          if (frame_captured) {
            if (perf::frame_rate_collection_epoch()) {
              perf::record_capture_frame(ctx->config.perf_session_id, disp->frame_rate_source());
            }
            pipeline_trace = img->pipeline_trace.value_or(platf::frame_pipeline_trace_t {});
            if (!pipeline_trace->capture_ready) {
              pipeline_trace->capture_ready = frame_timestamp;
            }
            pipeline_trace->convert_begin = std::chrono::steady_clock::now();
          }

          if ((frame_captured || nr_change_pending) && !frame_preconverted && img && pos->session->convert(*img)) {
            BOOST_LOG(error) << "Could not convert image"sv;
            ctx->shutdown_event->raise(true);

            continue;
          }

          if (frame_captured) {
            pipeline_trace->convert_end = std::chrono::steady_clock::now();
          }

          if (encode(ctx->frame_nr++, pos->session, ctx->packets, ctx->channel_data, frame_timestamp, std::move(pipeline_trace))) {
            BOOST_LOG(error) << "Could not encode video packet"sv;
            ctx->shutdown_event->raise(true);

            continue;
          }

          pos->session->request_normal_frame();
          perf::record_encode_submission(ctx->config.perf_session_id, !frame_captured);

          ++pos;
        })

        if (switch_display_event->peek()) {
          ec = platf::capture_e::reinit;
          return false;
        }

        return true;
      };

      auto pull_free_image_callback = [&img](std::shared_ptr<platf::img_t> &img_out) -> bool {
        img_out = img;
        img_out->frame_timestamp.reset();
        img_out->pipeline_trace.reset();
        return true;
      };

      auto status = disp->capture(push_captured_image_callback, pull_free_image_callback, &display_cursor);
      switch (status) {
        case platf::capture_e::reinit:
        case platf::capture_e::error:
        case platf::capture_e::ok:
        case platf::capture_e::timeout:
        case platf::capture_e::interrupted:
          return ec != platf::capture_e::ok ? ec : status;
      }
    }

    return encode_e::ok;
  }

  void
  captureThreadSync() {
    auto ref = capture_thread_sync.ref();

    std::vector<std::unique_ptr<sync_session_ctx_t>> synced_session_ctxs;

    auto &ctx = ref->encode_session_ctx_queue;
    auto lg = util::fail_guard([&]() {
      ctx.stop();

      for (auto &ctx : synced_session_ctxs) {
        ctx->shutdown_event->raise(true);
        ctx->join_event->raise(true);
      }

      for (auto &ctx : ctx.unsafe()) {
        ctx.shutdown_event->raise(true);
        ctx.join_event->raise(true);
      }
    });

    // Encoding and capture takes place on this thread
    platf::adjust_thread_priority(platf::thread_priority_e::high);

    std::vector<std::string> display_names;
    int display_p = -1;
    while (encode_run_sync(synced_session_ctxs, ctx, display_names, display_p) == encode_e::reinit) {}
  }

  void
  capture_async(
    safe::mail_t mail,
    config_t &config,
    std::uint64_t channel_data,
    std::optional<safe::mail_raw_t::event_t<dynamic_param_t>> dynamic_param_events,
    int packet_size) {
    auto shutdown_event = mail->event<bool>(mail::shutdown);

    auto images = std::make_shared<captured_frame_event_t::element_type>();
    auto lg = util::fail_guard([&]() {
      images->stop();
      shutdown_event->raise(true);
    });

    auto ref = capture_thread_async.ref();
    if (!ref) {
      return;
    }

    const bool accepts_system_capture = ref->encoder_p->platform_formats->dev_type == platf::mem_type_e::system ||
                                        (config.videoFormat == static_cast<int>(LI_PYROWAVE_VIDEO_FORMAT) &&
                                          config.dynamicRange == 0 && config.pre_encode_filter == platf::pre_encode_filter_e::none);
    {
      auto lock = ref->capture_policy.lock();
      if (!ref->capture_policy->attach(accepts_system_capture)) {
        BOOST_LOG(error) << "Cannot attach a GPU encoder while shared capture is serving a PyroWave CPU fallback"sv;
        return;
      }
    }
    auto admission_guard = util::fail_guard([&]() {
      images->stop();
      auto lock = ref->capture_policy.lock();
      ref->capture_policy->detach();
    });

    ref->capture_ctx_queue->raise(capture_ctx_t { images, config });

    if (!ref->capture_ctx_queue->running()) {
      return;
    }

    int frame_nr = 1;

    auto touch_port_event = mail->event<input::touch_port_t>(mail::touch_port);
    auto hdr_event = mail->event<hdr_info_t>(mail::hdr);
    auto idr_events = mail->event<bool>(mail::idr);
    auto resolution_change_event = mail->event<std::pair<std::uint32_t, std::uint32_t>>(mail::resolution_change);

    platf::adjust_thread_priority(platf::thread_priority_e::high);

    // Cache window capture mode check outside the loop
    const bool is_window_capture = (config::video.capture_target == "window");
    const bool is_pyrowave = config.videoFormat == static_cast<int>(LI_PYROWAVE_VIDEO_FORMAT);
#ifdef _WIN32
    bool pyrowave_gpu_disabled = false;
    platf::pyrowave_windows::gpu_output_policy_t pyrowave_output {config.dynamic_hdr_format};
    bool pyrowave_session_is_gpu = false;
    bool pyrowave_fallback_reinit_pending = false;
    bool pyrowave_terminal_failure_pending = false;
#endif

    int last_display_width = 0;
    int last_display_height = 0;

    float initial_scale_x = 1.0f;
    float initial_scale_y = 1.0f;

    while (!shutdown_event->peek() && images->running()) {
      // Wait for the main capture event when the display is being reinitialized
      if (ref->reinit_event.peek()) {
        BOOST_LOG(debug) << "[Display] Reinit event detected, waiting for display ready...";
        std::this_thread::sleep_for(20ms);
        continue;
      }

      std::shared_ptr<platf::display_t> display;
      {
        auto lg = ref->display_wp.lock();
        display = ref->display_wp->lock();
      }
      if (!display) {
        // cpp-condition-variable-20261121, wait_for: wake promptly on shutdown.
        shutdown_event->view(20ms);
        continue;
      }

      // Detect display resolution changes (e.g., rotation causing width/height swap)
      // For WGC window capture, display->width/height is monitor resolution, not window size
      const int current_width = display->width;
      const int current_height = display->height;

      // Helper lambda to compute even-aligned resolution with minimum 64
      auto compute_aligned_resolution = [](int dimension, float scale) {
        return std::max(64, (static_cast<int>(dimension * scale) + 1) & ~1);
      };

      // Initialize cached display dimensions on first iteration
      if (last_display_width == 0 && last_display_height == 0) {
        last_display_width = current_width;
        last_display_height = current_height;

        // Check if display orientation matches client request
        const bool display_is_portrait = (current_height > current_width);
        const bool client_wants_landscape = (config.width > config.height);
        const bool orientation_mismatch = !is_window_capture &&
                                          (display_is_portrait == client_wants_landscape);

        if (orientation_mismatch) {
          // When orientation mismatches, client width maps to display height and vice versa
          initial_scale_x = static_cast<float>(config.width) / current_height;
          initial_scale_y = static_cast<float>(config.height) / current_width;
          BOOST_LOG(info) << "Display orientation mismatch: display="
                          << current_width << "x" << current_height
                          << ", client=" << config.width << "x" << config.height
                          << " -> using display resolution";
        }
        else {
          initial_scale_x = static_cast<float>(config.width) / current_width;
          initial_scale_y = static_cast<float>(config.height) / current_height;
          BOOST_LOG(info) << "Initial display: " << current_width << "x" << current_height
                          << ", encoding: " << config.width << "x" << config.height
                          << ", scale: " << initial_scale_x << "x" << initial_scale_y;
        }

        config.width = compute_aligned_resolution(current_width, initial_scale_x);
        config.height = compute_aligned_resolution(current_height, initial_scale_y);

        resolution_change_event->raise(std::make_pair(
          static_cast<std::uint32_t>(current_width),
          static_cast<std::uint32_t>(current_height)));

        if (orientation_mismatch) {
          idr_events->raise(true);
        }
      }
      else if (!is_window_capture &&
               (current_width != last_display_width || current_height != last_display_height)) {
        const bool is_rotation = (last_display_width == current_height && last_display_height == current_width);

        BOOST_LOG(info) << "Display resolution changed: "
                        << last_display_width << "x" << last_display_height << " -> "
                        << current_width << "x" << current_height
                        << (is_rotation ? " (rotation)" : "");

        last_display_width = current_width;
        last_display_height = current_height;

        if (!config::video.dynamic_resolution_follow_display) {
          // Toggle off: keep the originally negotiated stream resolution and let the
          // encoder's scaler adapt. Avoids sending SS_RESOLUTION_CHANGE, which legacy
          // Moonlight clients (e.g. PSVita port) don't implement and would freeze on.
          BOOST_LOG(info) << "dynamic_resolution_follow_display=false: keeping stream at "
                          << config.width << "x" << config.height << " (scaler will adapt)";
        }
        else {
          if (is_rotation) {
            std::swap(initial_scale_x, initial_scale_y);
          }

          config.width = compute_aligned_resolution(current_width, initial_scale_x);
          config.height = compute_aligned_resolution(current_height, initial_scale_y);

          BOOST_LOG(info) << "New encoding resolution: " << config.width << "x" << config.height
                          << " (scale: " << initial_scale_x << "x" << initial_scale_y << ")";

          resolution_change_event->raise(std::make_pair(
            static_cast<std::uint32_t>(current_width),
            static_cast<std::uint32_t>(current_height)));

          idr_events->raise(true);
          std::this_thread::sleep_for(100ms);
        }
      }

      const auto &encoder = *ref->encoder_p;
      std::unique_ptr<platf::encode_device_t> encode_device;
      std::function<std::unique_ptr<encode_session_t>()> session_factory;
      std::function<void()> backend_failure_handler;

      if (is_pyrowave) {
        const auto pyrowave_colorspace = colorspace_from_client_config(config, display->is_hdr());
        const auto pyrowave_colorspace_name =
          pyrowave_colorspace.colorspace == colorspace_e::bt2020    ? "BT.2020/PQ"sv :
          pyrowave_colorspace.colorspace == colorspace_e::bt2020hlg ? "BT.2020/HLG"sv :
          pyrowave_colorspace.colorspace == colorspace_e::bt2020sdr ? "BT.2020/SDR"sv :
          pyrowave_colorspace.colorspace == colorspace_e::rec709    ? "BT.709"sv :
                                                                      "unknown"sv;
        BOOST_LOG(info) << "[PyroWaveSession] encode color contract"
                        << ": colorspace=" << pyrowave_colorspace_name
                        << ", range=" << (pyrowave_colorspace.full_range ? "full"sv : "limited"sv)
                        << ", bitDepth=" << pyrowave_colorspace.bit_depth
                        << ", chroma=" << (config.chromaSamplingType == 0 ? "4:2:0"sv : "4:4:4"sv)
                        << ", dynamicRange=" << config.dynamicRange
                        << ", encoderCscMode=" << config.encoderCscMode;
#ifdef _WIN32
        if (!platf::pyrowave_windows::color_metadata_for(pyrowave_colorspace)) {
          BOOST_LOG(error) << "PyroWave capture color space cannot satisfy the negotiated signal; "
                           << "HDR requires an HDR display or an HDR-producing enhancement pipeline"sv;
          return;
        }
        const auto pyrowave_frame_rate_num = config.frameRateNum > 0 ? config.frameRateNum : config.framerate;
        const auto pyrowave_frame_rate_den = config.frameRateNum > 0 && config.frameRateDen > 0 ? config.frameRateDen : 1;
        // A capture wait timeout is not an encoding rate limit: queued images
        // are returned immediately. Budget at the negotiated rate, not the
        // static-content refresh floor or a per-frame measured interval.
        BOOST_LOG(info) << "[PyroWaveSession] rate-control budget frame rate="
                        << pyrowave_frame_rate_num << '/' << pyrowave_frame_rate_den
                        << " fps (negotiated)";
        // videoBroadcastThread inserts a 32-byte video packet header into an
        // outer payload whose budget is packetsize + 16 bytes. Keep each
        // PyroWave wire packet inside exactly one outer RTP payload so that
        // the client can recover a missing inner block before frame copy.
        constexpr std::size_t pyrowave_outer_header_overhead = 16u;
        const auto outer_packet_size = packet_size > 0 ? static_cast<std::size_t>(packet_size) : 0u;
        const auto outer_payload_capacity = outer_packet_size > pyrowave_outer_header_overhead ? outer_packet_size - pyrowave_outer_header_overhead : 0u;
        const auto pyrowave_packet_boundary = outer_payload_capacity > LI_PYROWAVE_WIRE_FEC_HEADER_SIZE ? outer_payload_capacity - LI_PYROWAVE_WIRE_FEC_HEADER_SIZE : 0u;
        BOOST_LOG(debug) << "[PyroWaveSession] transport geometry"
                         << ", frame_size=" << config.width << 'x' << config.height
                         << ", frame_rate=" << (config.frameRateNum > 0 ? config.frameRateNum : config.framerate)
                         << '/' << (config.frameRateNum > 0 && config.frameRateDen > 0 ? config.frameRateDen : 1)
                         << ", requested_packet_size=" << packet_size
                         << ", outer_payload_capacity=" << outer_payload_capacity
                         << ", inner_payload_boundary=" << pyrowave_packet_boundary
                         << ", wire_packet_boundary="
                         << (pyrowave_packet_boundary == 0 ? 0u : pyrowave_packet_boundary + LI_PYROWAVE_WIRE_FEC_HEADER_SIZE);
        if (pyrowave_packet_boundary <= LI_PYROWAVE_WIRE_FEC_HEADER_SIZE ||
            pyrowave_packet_boundary > LI_PYROWAVE_MAX_PACKET_SIZE - LI_PYROWAVE_WIRE_FEC_HEADER_SIZE) {
          BOOST_LOG(error) << "PyroWave backend rejected invalid transport packet boundary: "
                           << pyrowave_packet_boundary;
          return;
        }
        const bool pyrowave_cpu_fallback_allowed =
          config.dynamicRange == 0 &&
          config.pre_encode_filter == platf::pre_encode_filter_e::none;
        // These callbacks run after this branch ends. Copy branch-local
        // invariants; only the enclosing capture state may be referenced.
        session_factory = [&config, &display, &ref,
                            &pyrowave_gpu_disabled, &pyrowave_session_is_gpu, &pyrowave_output,
                            &pyrowave_fallback_reinit_pending, &pyrowave_terminal_failure_pending,
                            pyrowave_packet_boundary,
                            pyrowave_frame_rate_num, pyrowave_frame_rate_den,
                            pyrowave_cpu_fallback_allowed]() -> std::unique_ptr<encode_session_t> {
          pyrowave_session_is_gpu = false;
          if (!pyrowave_gpu_disabled) {
            if (auto base_display = std::dynamic_pointer_cast<platf::dxgi::display_vram_t>(display)) {
              auto gpu_session = platf::pyrowave_windows::make_gpu_encoder(
                base_display, config, pyrowave_packet_boundary,
                pyrowave_frame_rate_num,
                pyrowave_frame_rate_den, pyrowave_output);
              if (gpu_session) {
                pyrowave_session_is_gpu = true;
                return gpu_session;
              }

              if (!pyrowave_cpu_fallback_allowed) {
                pyrowave_fallback_reinit_pending = false;
                pyrowave_terminal_failure_pending = true;
                BOOST_LOG(error) << "PyroWave GPU backend could not be initialized; "
                                 << "the requested HDR or enhancement path has no CPU fallback"sv;
                return nullptr;
              }

              pyrowave_gpu_disabled = true;
            }
          }

          if (!pyrowave_cpu_fallback_allowed) {
            pyrowave_fallback_reinit_pending = false;
            pyrowave_terminal_failure_pending = true;
            BOOST_LOG(error) << "PyroWave GPU backend is unavailable; CPU staging cannot satisfy "
                             << "the requested HDR or enhancement path"sv;
            return nullptr;
          }
          if (!std::dynamic_pointer_cast<platf::dxgi::display_ram_t>(display)) {
            auto lock = ref->capture_policy.lock();
            if (!std::dynamic_pointer_cast<platf::dxgi::display_vram_t>(display) ||
                !ref->capture_policy->request_system_capture()) {
              pyrowave_fallback_reinit_pending = false;
              pyrowave_terminal_failure_pending = true;
              BOOST_LOG(error) << "PyroWave CPU fallback cannot change the capture type of other active sessions"sv;
              return nullptr;
            }
            pyrowave_fallback_reinit_pending = true;
            ref->force_system_capture.store(true, std::memory_order_release);
            ref->reinit_event.raise(true);
            BOOST_LOG(warning) << "PyroWave GPU backend unavailable; requesting system-memory capture for this session"sv;
            return nullptr;
          }
          // The first CPU attempt after a GPU failure is reached only after
          // the shared capture thread has been asked to reinitialize.  Once
          // this factory is entered, a later CPU failure is a real terminal
          // failure rather than the pending fallback transition.
          pyrowave_fallback_reinit_pending = false;
          auto cpu_session = platf::pyrowave_windows::make_encoder(
            config.width, config.height, pyrowave_packet_boundary,
            (config.encoderCscMode & 0x1) != 0,
            config.dynamicRange,
            config.bitrate,
            pyrowave_frame_rate_num,
            pyrowave_frame_rate_den,
            config.perf_session_id);
          if (!cpu_session) {
            BOOST_LOG(error) << "PyroWave CPU backend could not be initialized"sv;
          }
          return cpu_session;
        };
        backend_failure_handler = [&ref, &shutdown_event,
                                    &pyrowave_gpu_disabled, &pyrowave_session_is_gpu, &pyrowave_output,
                                    &pyrowave_fallback_reinit_pending, &pyrowave_terminal_failure_pending,
                                    pyrowave_cpu_fallback_allowed]() {
          if (pyrowave_terminal_failure_pending) {
            pyrowave_terminal_failure_pending = false;
            BOOST_LOG(error) << "PyroWave backend initialization failed with no supported fallback; ending video session"sv;
            shutdown_event->raise(true);
          }
          else if (pyrowave_session_is_gpu && pyrowave_output.retry_with_fresh_gpu()) {
            // An unsuccessful submission or fence wait may leave ownership unknown.
            // The encode loop destroys this encoder before the factory creates fresh interop resources.
            BOOST_LOG(warning) << "PyroWave GPU backend failed; retrying this stream with a fresh whole-frame GPU encoder"sv;
          }
          else if (pyrowave_session_is_gpu && !pyrowave_cpu_fallback_allowed) {
            pyrowave_session_is_gpu = false;
            pyrowave_fallback_reinit_pending = false;
            BOOST_LOG(error) << "PyroWave GPU backend failed; the requested HDR or enhancement path "
                             << "cannot fall back to CPU staging"sv;
            shutdown_event->raise(true);
          }
          else if (pyrowave_session_is_gpu) {
            pyrowave_session_is_gpu = false;
            pyrowave_gpu_disabled = true;
            {
              auto lock = ref->capture_policy.lock();
              if (!ref->capture_policy->request_system_capture()) {
                pyrowave_fallback_reinit_pending = false;
                BOOST_LOG(error) << "PyroWave GPU backend failed; preserving capture for other active sessions"sv;
                shutdown_event->raise(true);
                return;
              }
            }
            pyrowave_fallback_reinit_pending = true;
            ref->force_system_capture.store(true, std::memory_order_release);
            ref->reinit_event.raise(true);
            BOOST_LOG(warning) << "PyroWave GPU backend failed; requesting shared system-memory capture reinitialization"sv;
          }
          else if (pyrowave_fallback_reinit_pending) {
            // A failed GPU factory has already requested display reinit. The
            // encoder loop must return and let the shared capture owner finish
            // that transition; shutting down here would defeat the fallback.
            BOOST_LOG(debug) << "PyroWave fallback reinitialization is pending; waiting for the shared capture thread"sv;
          }
          else {
            BOOST_LOG(error) << "PyroWave CPU backend failed; ending video session"sv;
            shutdown_event->raise(true);
          }
        };
#endif
      }
      else {
        strip_unusable_pre_encode_filter(*display, config);
        encode_device = make_encode_device(*display, encoder, config);
        if (!encode_device) {
          return;
        }
      }

      // Absolute mouse coordinates require that the dimensions of the screen are known
      touch_port_event->raise(make_port(display.get(), config));

      // Update client with our current HDR display state
      hdr_info_t hdr_info = std::make_unique<hdr_info_raw_t>(false);
      const auto hdr_colorspace = is_pyrowave ? colorspace_from_client_config(config, display->is_hdr()) : encode_device->colorspace;
      if (colorspace_is_hdr(hdr_colorspace)) {
        if (get_effective_hdr_metadata(display.get(), config, hdr_info->metadata)) {
          hdr_info->enabled = true;
        }
        else if (is_pyrowave) {
          // Static mastering metadata is optional for the PyroWave
          // presentation path. Keep the negotiated PQ/HLG signal active and
          // let the client present a degraded HDR colorspace without
          // fabricating mastering or content-light values.
          hdr_info->enabled = true;
          BOOST_LOG(warning) << "PyroWave HDR metadata unavailable; keeping the HDR colorspace and presenting without static metadata"sv;
        }
        else {
          BOOST_LOG(error) << "Couldn't get display HDR metadata when colorspace indicates it should have one";
        }
      }
      hdr_event->raise(std::move(hdr_info));

      encode_run(
        frame_nr,
        mail, images,
        config, display,
        std::move(encode_device),
        ref->reinit_event, *ref->encoder_p,
        channel_data, dynamic_param_events,
        std::move(session_factory), std::move(backend_failure_handler));
    }
  }

  void
  capture(
    safe::mail_t mail,
    config_t config,
    std::uint64_t channel_data,
    std::optional<safe::mail_raw_t::event_t<dynamic_param_t>> dynamic_param_events,
    int packet_size) {
    // The encoder is taken once for this session. Nothing resets it to null any more (the probe publishes a new snapshot or leaves the old one), so this
    // only refuses when no probe ever succeeded; the caller then ends the session with a clean video-ended stop instead of dereferencing null.
    const auto encoder_for_session = current_encoder();
    if (!encoder_for_session) {
      BOOST_LOG(error) << "Cannot start capture: no video encoder has been chosen (the encoder probe has not succeeded)"sv;
      return;
    }
#ifdef _WIN32
    if (config.videoFormat == static_cast<int>(LI_PYROWAVE_VIDEO_FORMAT)) {
      // PyroWave uses the same shared capture coordinator and encoder-loop
      // pacing as the legacy backends. Its session factory is selected inside
      // capture_async, so display reinit and system-memory fallback remain
      // owned by the capture thread.
      capture_async(std::move(mail), config, channel_data, dynamic_param_events, packet_size);
      return;
    }
#endif
    auto idr_events = mail->event<bool>(mail::idr);

    idr_events->raise(true);
    if (encoder_for_session->flags & PARALLEL_ENCODING) {
      capture_async(std::move(mail), config, channel_data, dynamic_param_events, packet_size);
    }
    else {
      safe::signal_t join_event;
      auto ref = capture_thread_sync.ref();
      ref->encode_session_ctx_queue.raise(sync_session_ctx_t {
        &join_event,
        mail->event<bool>(mail::shutdown),
        mail::man->queue<packet_t>(mail::video_packets),
        std::move(idr_events),
        mail->event<hdr_info_t>(mail::hdr),
        mail->event<input::touch_port_t>(mail::touch_port),
        config,
        1,
        channel_data,
      });

      // Wait for join signal
      join_event.view();
    }
  }

  enum validate_flag_e {
    VUI_PARAMS = 0x01,  ///< VUI parameters
  };

  int
  validate_config(std::shared_ptr<platf::display_t> disp, const encoder_t &encoder, const config_t &config) {
    auto encode_device = make_encode_device(*disp, encoder, config);
    if (!encode_device) {
      return -1;
    }

    auto session = make_encode_session(disp.get(), encoder, config, disp->width, disp->height, std::move(encode_device), true);
    if (!session) {
      return -1;
    }

    {
      // Image buffers are large, so we use a separate scope to free it immediately after convert()
      auto img = disp->alloc_img();
      if (!img || disp->dummy_img(img.get()) || session->convert(*img)) {
        return -1;
      }
    }

    session->request_idr_frame();

    auto packets = mail::man->queue<packet_t>(mail::video_packets);
    auto encode_start = std::chrono::steady_clock::now();
    while (!packets->peek()) {
      if (encode(1, session, packets, 0, {}, {})) {
        return -1;
      }
      // Timeout protection: if encoding takes more than 5 seconds, it's likely hung
      if (std::chrono::steady_clock::now() - encode_start > std::chrono::seconds(5)) {
        BOOST_LOG(error) << "validate_config: encode timed out (5s), encoder may be incompatible with current settings";
        return -1;
      }
    }

    auto packet = packets->pop();
    if (!packet->is_idr()) {
      BOOST_LOG(error) << "First packet type is not an IDR frame"sv;

      return -1;
    }

    int flag = 0;

    // This check only applies for H.264 and HEVC
    if (config.videoFormat <= 1) {
      if (auto packet_avcodec = dynamic_cast<packet_raw_avcodec *>(packet.get())) {
        if (cbs::validate_sps(packet_avcodec->av_packet, config.videoFormat ? AV_CODEC_ID_H265 : AV_CODEC_ID_H264)) {
          flag |= VUI_PARAMS;
        }
      }
      else {
        // Don't check it for non-avcodec encoders.
        flag |= VUI_PARAMS;
      }
    }

    return flag;
  }

  /**
   * @brief Validate encoder configuration, with optional NTSC framerate fallback.
   * @details If the integer framerate fails, try NTSC framerate (e.g., 120 -> 119.88fps).
   * @param disp Display device
   * @param encoder Encoder to test
   * @param config Configuration to test
   * @param try_ntsc_fallback Whether to try NTSC framerate if integer framerate fails
   * @return Validation flags on success, -1 on failure
   */
  int
  validate_config_with_fallback(std::shared_ptr<platf::display_t> disp, const encoder_t &encoder, config_t &config, bool try_ntsc_fallback = true) {
    // First try with the original framerate
    auto result = validate_config(disp, encoder, config);
    if (result >= 0) {
      return result;
    }

    // If failed and NTSC fallback is enabled, try NTSC framerate
    if (try_ntsc_fallback) {
      int ntsc_num, ntsc_den;
      if (get_ntsc_framerate(config.framerate, ntsc_num, ntsc_den)) {
        BOOST_LOG(info) << "Integer framerate " << config.framerate << "fps failed, trying NTSC framerate "
                        << ntsc_num << "/" << ntsc_den << " (" << (double) ntsc_num / ntsc_den << "fps)";

        config.frameRateNum = ntsc_num;
        config.frameRateDen = ntsc_den;

        result = validate_config(disp, encoder, config);
        if (result >= 0) {
          BOOST_LOG(info) << "NTSC framerate " << (double) ntsc_num / ntsc_den << "fps succeeded";
          return result;
        }

        // Reset to integer framerate if NTSC also failed
        config.frameRateNum = 0;
        config.frameRateDen = 1;
        BOOST_LOG(warning) << "NTSC framerate fallback also failed";
      }
    }

    return -1;
  }

  /// The encoder the previous process of this install was probing when it ended (src/encoder_probe_guard.h), read once per process.
  static const std::string &
  interrupted_probe_of_previous_process() {
    static const std::string name = encoder_probe_guard::take_interrupted(platf::appdata());
    return name;
  }

  static bool
  validate_encoder_detailed(
    encoder_t &encoder,
    bool expect_failure,
    const std::optional<std::string> &probe_capture_override,
    const std::string &probe_display_name,
    std::string *failure,
    bool every_codec) {
    auto fail_with = [failure](const char *reason) {
      if (failure) *failure = reason;
      return false;
    };
    // The previous start ended inside the probe of this encoder (a crash in the graphics driver): leave it out for this process, so the start gets through and
    // the other encoders run. A person who asked for this encoder, and a check the person started (every_codec), are not held back.
    // The marker of the previous process is read first, on every path (an encoder set in the settings, a check the person started): the marker written below would
    // otherwise replace it before it was ever read, and the next start would walk into the same crash again.
    const auto &interrupted_by_previous = interrupted_probe_of_previous_process();
    if (encoder_probe_guard::should_skip(interrupted_by_previous, std::string { encoder.name }, config::video.encoder, every_codec)) {
      BOOST_LOG(warning) << "Skipping encoder ["sv << encoder.name << "]: the previous start ended while it was being probed; it is tried again at the next start"sv;
      return fail_with("previous_start_crashed");
    }
    const encoder_probe_guard::scope_t probe_marker { platf::appdata(), std::string { encoder.name } };
    std::shared_ptr<platf::display_t> disp;
    const auto configured_capture_backend = config::video.capture;

    BOOST_LOG(info) << "Trying encoder ["sv << encoder.name << ']';
    auto fg = util::fail_guard([&]() {
      BOOST_LOG(info) << "Encoder ["sv << encoder.name << "] failed"sv;
    });

    if (probe_capture_override) {
      BOOST_LOG(info) << "Temporarily using capture backend ["sv << *probe_capture_override
                      << "] for encoder probe while configured capture backend is ["sv
                      << configured_capture_backend << "]"sv;
    }

    // Quick GPU compatibility check: skip encoders that definitely won't work on this GPU
    // This optimization prevents testing encoders on incompatible hardware (e.g., NVIDIA NVENC on AMD GPU)
    // Extract GPU vendor from encoder name or check against known incompatible combinations
    if (encoder.name.find("nvenc") != std::string::npos || encoder.name.find("cuda") != std::string::npos) {
      // NVIDIA encoders - would need NVIDIA GPU
      // We'll let the actual validation fail naturally, but at a fast level
    }
    else if (encoder.name.find("quicksync") != std::string::npos || encoder.name.find("qsv") != std::string::npos) {
      // Intel QuickSync - would need Intel GPU
      // We'll let the actual validation fail naturally
    }

    auto test_hevc = every_codec ? !(encoder.flags & H264_ONLY) : active_hevc_mode >= 2 || (active_hevc_mode == 0 && !(encoder.flags & H264_ONLY));
    auto test_av1 = every_codec ? !(encoder.flags & H264_ONLY) : active_av1_mode >= 2 || (active_av1_mode == 0 && !(encoder.flags & H264_ONLY));

    encoder.h264.capabilities.set();
    encoder.hevc.capabilities.set();
    encoder.av1.capabilities.set();

    // First, test encoder viability
    // Note: videoFormat starts at 0 (H.264), will be changed to 1 (HEVC) or 2 (AV1) later if needed
    config_t config_max_ref_frames { 1920, 1080, 60, 1000, 1, 1, 1, 0, 0, 0, 0 };
    config_t config_autoselect { 1920, 1080, 60, 1000, 1, 1, 0, 0, 0, 0, 0 };
    if (probe_capture_override) {
      config_max_ref_frames.capture_backend_override = *probe_capture_override;
      config_autoselect.capture_backend_override = *probe_capture_override;
    }

    // If the encoder isn't supported at all (not even H.264), bail early
    reset_display(disp, encoder.platform_formats->dev_type, probe_display_name, config_autoselect);
    if (!disp) {
      return fail_with("display");
    }
    if (!disp->is_codec_supported(encoder.h264.name, config_autoselect)) {
      fg.disable();
      BOOST_LOG(info) << "Encoder ["sv << encoder.name << "] is not supported on this GPU"sv;
      return fail_with("unsupported_gpu");
    }

    // If we're expecting failure, use the autoselect ref config first since that will always succeed
    // if the encoder is available.
    auto max_ref_frames_h264 = expect_failure ? -1 : validate_config(disp, encoder, config_max_ref_frames);
    auto autoselect_h264 = max_ref_frames_h264 >= 0 ? max_ref_frames_h264 : validate_config(disp, encoder, config_autoselect);
    if (autoselect_h264 < 0) {
      return fail_with("h264_session");
    }
    else if (expect_failure) {
      // We expected failure, but actually succeeded. Do the max_ref_frames probe we skipped.
      max_ref_frames_h264 = validate_config(disp, encoder, config_max_ref_frames);
    }

    std::vector<std::pair<validate_flag_e, encoder_t::flag_e>> packet_deficiencies {
      { VUI_PARAMS, encoder_t::VUI_PARAMETERS },
    };

    for (auto [validate_flag, encoder_flag] : packet_deficiencies) {
      encoder.h264[encoder_flag] = (max_ref_frames_h264 & validate_flag && autoselect_h264 & validate_flag);
    }

    encoder.h264[encoder_t::REF_FRAMES_RESTRICT] = max_ref_frames_h264 >= 0;
    encoder.h264[encoder_t::PASSED] = true;

    if (test_hevc) {
      config_max_ref_frames.videoFormat = 1;
      config_autoselect.videoFormat = 1;

      if (disp->is_codec_supported(encoder.hevc.name, config_autoselect)) {
        auto max_ref_frames_hevc = validate_config(disp, encoder, config_max_ref_frames);

        // If H.264 succeeded with max ref frames specified, assume that we can count on
        // HEVC to also succeed with max ref frames specified if HEVC is supported.
        auto autoselect_hevc = (max_ref_frames_hevc >= 0 || max_ref_frames_h264 >= 0) ?
                                 max_ref_frames_hevc :
                                 validate_config(disp, encoder, config_autoselect);

        for (auto [validate_flag, encoder_flag] : packet_deficiencies) {
          encoder.hevc[encoder_flag] = (max_ref_frames_hevc & validate_flag && autoselect_hevc & validate_flag);
        }

        encoder.hevc[encoder_t::REF_FRAMES_RESTRICT] = max_ref_frames_hevc >= 0;
        encoder.hevc[encoder_t::PASSED] = max_ref_frames_hevc >= 0 || autoselect_hevc >= 0;
      }
      else {
        BOOST_LOG(info) << "Encoder ["sv << encoder.hevc.name << "] is not supported on this GPU"sv;
        encoder.hevc.capabilities.reset();
      }
    }
    else {
      // Clear all cap bits for HEVC if we didn't probe it
      encoder.hevc.capabilities.reset();
    }

    if (test_av1) {
      config_max_ref_frames.videoFormat = 2;
      config_autoselect.videoFormat = 2;

      if (disp->is_codec_supported(encoder.av1.name, config_autoselect)) {
        auto max_ref_frames_av1 = validate_config(disp, encoder, config_max_ref_frames);

        // If H.264 succeeded with max ref frames specified, assume that we can count on
        // AV1 to also succeed with max ref frames specified if AV1 is supported.
        auto autoselect_av1 = (max_ref_frames_av1 >= 0 || max_ref_frames_h264 >= 0) ?
                                max_ref_frames_av1 :
                                validate_config(disp, encoder, config_autoselect);

        for (auto [validate_flag, encoder_flag] : packet_deficiencies) {
          encoder.av1[encoder_flag] = (max_ref_frames_av1 & validate_flag && autoselect_av1 & validate_flag);
        }

        encoder.av1[encoder_t::REF_FRAMES_RESTRICT] = max_ref_frames_av1 >= 0;
        encoder.av1[encoder_t::PASSED] = max_ref_frames_av1 >= 0 || autoselect_av1 >= 0;
      }
      else {
        BOOST_LOG(info) << "Encoder ["sv << encoder.av1.name << "] is not supported on this GPU"sv;
        encoder.av1.capabilities.reset();
      }
    }
    else {
      // Clear all cap bits for AV1 if we didn't probe it
      encoder.av1.capabilities.reset();
    }

    // Test HDR and YUV444 support
    {
#ifdef _WIN32
      const bool is_rdp_session = display_device::w_utils::is_current_session_rdp();
#else
      const bool is_rdp_session = false;
#endif

      // H.264 is special because encoders may support YUV 4:4:4 without supporting 10-bit color depth
      if (encoder.flags & YUV444_SUPPORT) {
        config_t config_h264_yuv444 { 1920, 1080, 60, 1000, 1, 1, 0, 0, 0, 0, 1 };
        encoder.h264[encoder_t::YUV444] = disp->is_codec_supported(encoder.h264.name, config_h264_yuv444) &&
                                          validate_config(disp, encoder, config_h264_yuv444) >= 0;
      }
      else {
        encoder.h264[encoder_t::YUV444] = false;
      }

      // HDR is not supported with H.264
      encoder.h264[encoder_t::DYNAMIC_RANGE] = false;

      // Skip HDR testing in RDP/virtual display environments
      if (is_rdp_session) {
        BOOST_LOG(info) << "Skipping HDR testing in RDP environment";
        encoder.hevc[encoder_t::DYNAMIC_RANGE] = false;
        encoder.av1[encoder_t::DYNAMIC_RANGE] = false;
        auto test_yuv444 = [&](auto &codec, int video_format) {
          config_t config { 1920, 1080, 60, 1000, 1, 1, 0, 0, 0, 0, 1 };
          config.videoFormat = video_format;
          if (probe_capture_override) {
            config.capture_backend_override = *probe_capture_override;
          }
          codec[encoder_t::YUV444] = codec[encoder_t::PASSED] && (encoder.flags & YUV444_SUPPORT) &&
                                     disp->is_codec_supported(codec.name, config) &&
                                     validate_config(disp, encoder, config) >= 0;
        };
        test_yuv444(encoder.hevc, 1);
        test_yuv444(encoder.av1, 2);
      }
      else {
        config_t generic_hdr_config = { 1920, 1080, 60, 1000, 1, 1, 0, 3, 1, 1, 0 };
        if (probe_capture_override) {
          generic_hdr_config.capture_backend_override = *probe_capture_override;
        }

        // Reset the display since we're switching from SDR to HDR
        reset_display(disp, encoder.platform_formats->dev_type, probe_display_name, generic_hdr_config);
        if (!disp) {
          return fail_with("display");
        }

        auto test_hdr_and_yuv444 = [&](auto &flag_map, int video_format) {
          if (!flag_map[encoder_t::PASSED]) {
            flag_map[encoder_t::DYNAMIC_RANGE] = false;
            flag_map[encoder_t::YUV444] = false;
            return;
          }

          auto config = generic_hdr_config;
          config.videoFormat = video_format;
          auto encoder_codec_name = encoder.codec_from_config(config).name;

          // Test 4:4:4 HDR first. If 4:4:4 is supported, 4:2:0 should also be supported.
          if (encoder.flags & YUV444_SUPPORT) {
            config.chromaSamplingType = 1;
            if (disp->is_codec_supported(encoder_codec_name, config) &&
                validate_config(disp, encoder, config) >= 0) {
              flag_map[encoder_t::DYNAMIC_RANGE] = true;
              flag_map[encoder_t::YUV444] = true;
              return;
            }
          }
          flag_map[encoder_t::YUV444] = false;

          // Test 4:2:0 HDR
          config.chromaSamplingType = 0;
          flag_map[encoder_t::DYNAMIC_RANGE] = disp->is_codec_supported(encoder_codec_name, config) &&
                                               validate_config(disp, encoder, config) >= 0;
        };

        test_hdr_and_yuv444(encoder.hevc, 1);
        test_hdr_and_yuv444(encoder.av1, 2);
      }
    }

    encoder.h264[encoder_t::VUI_PARAMETERS] = encoder.h264[encoder_t::VUI_PARAMETERS] && !config::sunshine.flags[config::flag::FORCE_VIDEO_HEADER_REPLACE];
    encoder.hevc[encoder_t::VUI_PARAMETERS] = encoder.hevc[encoder_t::VUI_PARAMETERS] && !config::sunshine.flags[config::flag::FORCE_VIDEO_HEADER_REPLACE];

    if (!encoder.h264[encoder_t::VUI_PARAMETERS]) {
      BOOST_LOG(warning) << encoder.name << ": h264 missing sps->vui parameters"sv;
    }
    if (encoder.hevc[encoder_t::PASSED] && !encoder.hevc[encoder_t::VUI_PARAMETERS]) {
      BOOST_LOG(warning) << encoder.name << ": hevc missing sps->vui parameters"sv;
    }

    fg.disable();
    return true;
  }

  bool
  validate_encoder(
    encoder_t &encoder,
    bool expect_failure,
    const std::optional<std::string> &probe_capture_override,
    const std::string &probe_display_name) {
    return validate_encoder_detailed(encoder, expect_failure, probe_capture_override, probe_display_name, nullptr, false);
  }

  std::vector<std::string>
  encoder_backend_names() {
    std::vector<std::string> names;
    for (const auto *encoder : encoders) {
      names.emplace_back(encoder->name);
    }
    return names;
  }

  doctor_encoder_result_t
  doctor_probe_encoder(const std::string &name) {
    doctor_encoder_result_t result;
    result.name = name;
    const auto found = std::find_if(encoders.begin(), encoders.end(), [&](const encoder_t *encoder) { return encoder->name == name; });
    if (found == encoders.end()) {
      result.skipped_reason = "unknown";
      return result;
    }
    std::unique_lock lock { probe_mutex(), doctor_probe_wait };
    if (!lock.owns_lock()) {
      result.skipped_reason = "busy";
      return result;
    }
    // A probe with no active display locks DXGI on Windows 11 24H2 (see allow_encoder_probing).
    if (!any_display_active()) {
      result.skipped_reason = "no_display";
      return result;
    }
    const auto begin = std::chrono::steady_clock::now();
    const auto capture_override = capture_override_for_encoder_probe();
    const auto display_name = display_device::get_display_name(config::video.output_name);
    // The copy keeps the host's own capability flags untouched.
    encoder_t probe = **found;
    std::string failure;
    result.ran = true;
    result.usable = validate_encoder_detailed(probe, false, capture_override, display_name, &failure, true);
    result.failure = result.usable ? std::string {} : (failure.empty() ? std::string { "h264_session" } : failure);
    auto codec = [](const auto &flags, bool tested) {
      doctor_codec_result_t out;
      out.tested = tested;
      out.passed = tested && flags[encoder_t::PASSED];
      out.hdr = out.passed && flags[encoder_t::DYNAMIC_RANGE];
      out.yuv444 = out.passed && flags[encoder_t::YUV444];
      return out;
    };
    const bool more_codecs = result.usable && !(probe.flags & H264_ONLY);
    result.h264 = codec(probe.h264, true);
    result.hevc = codec(probe.hevc, more_codecs);
    result.av1 = codec(probe.av1, more_codecs);
    if (!result.usable) result.h264.passed = false;
    result.elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin).count();
    return result;
  }

  doctor_capture_result_t
  doctor_probe_capture(std::chrono::milliseconds budget) {
    doctor_capture_result_t result;
    std::unique_lock lock { probe_mutex(), doctor_probe_wait };
    if (!lock.owns_lock()) {
      result.skipped_reason = "busy";
      return result;
    }
    if (!any_display_active()) {
      result.skipped_reason = "no_display";
      return result;
    }
    result.ran = true;
    const auto chosen_for_doctor = current_encoder();
    const encoder_t *encoder = chosen_for_doctor ? chosen_for_doctor.get() : encoders.front();
    config_t config { 1920, 1080, 60, 1000, 1, 1, 0, 0, 0, 0, 0 };
    result.method = config::video.capture.empty() ? std::string { "auto" } : config::video.capture;
    // The VDD producer only publishes frames during a stream; capture through its probe stand-in, like the encoder probe.
    if (const auto stand_in = capture_override_for_encoder_probe()) {
      config.capture_backend_override = *stand_in;
      result.method += " → " + *stand_in;
    }
    result.display = display_device::get_display_name(config::video.output_name);
    const auto begin = std::chrono::steady_clock::now();
    auto disp = platf::display(encoder->platform_formats->dev_type, result.display, config);
    if (!disp) {
      result.failure = "open";
      return result;
    }
    result.width = disp->width;
    result.height = disp->height;
    auto img = disp->alloc_img();
    if (!img) {
      result.failure = "error";
      return result;
    }
    const auto deadline = begin + budget;
    bool captured = false;
    auto push = [&](std::shared_ptr<platf::img_t> &&frame, bool frame_captured) -> bool {
      if (frame_captured && frame) {
        captured = true;
        result.first_frame_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin).count();
        return false;
      }
      return std::chrono::steady_clock::now() < deadline;
    };
    auto pull = [&img](std::shared_ptr<platf::img_t> &img_out) -> bool {
      img_out = img;
      img_out->frame_timestamp.reset();
      img_out->pipeline_trace.reset();
      return true;
    };
    bool cursor = false;
    const auto status = disp->capture(push, pull, &cursor);
    result.ok = captured;
    if (!captured) result.failure = status == platf::capture_e::error ? "error" : "no_frame";
    return result;
  }

  void
  forget_encoder_probe_result() {
    probe_memo.forget();
  }

  int
  probe_encoders(std::optional<probe_target_t> target) {
    std::lock_guard probe_lock { probe_mutex() };
    last_encoder_probe_result = {
      probe_error_e::none,
      "Encoder probe succeeded.",
      {}
    };

    if (!allow_encoder_probing()) {
      encoder_status_valid.store(false, std::memory_order_release);
      probe_memo.forget();
      // Error already logged
      return -1;
    }

    // The probe never touches the encoder the sessions use: it validates private copies of the candidates and publishes the winner at the end.
    // A failed probe leaves the previous snapshot in place, so a capture that starts meanwhile still has an encoder.
    const auto previous = current_encoder();
    bool probe_succeeded = false;
    const int modes_before_probe[2] { active_hevc_mode, active_av1_mode };
    auto failed_probe_guard = util::fail_guard([&]() {
      if (!probe_succeeded) {
        // The probe rewrites the codec modes while it runs; a failed one must not leave half of that behind for the sessions that still run.
        active_hevc_mode = modes_before_probe[0];
        active_av1_mode = modes_before_probe[1];
        encoder_status_valid.store(false, std::memory_order_release);
        probe_memo.forget();
      }
    });
    std::deque<encoder_t> candidate_storage;
    std::vector<encoder_t *> encoder_list;
    for (const auto *candidate : encoders) {
      candidate_storage.push_back(*candidate);
      encoder_list.push_back(&candidate_storage.back());
    }

    // If we already have a good encoder, check to see if another probe is required
    const auto last_probe = probe_memo.last();
    const auto options = probe_options_digest();
    if (!target && previous && !(previous->flags & ALWAYS_REPROBE) && last_probe && last_probe->options == options && !platf::needs_encoder_reenumeration()) {
      BOOST_LOG(info) << "Using cached encoder validation results";
      probe_succeeded = true;
      encoder_status_valid.store(true, std::memory_order_release);
      return 0;
    }

    const auto probe_capture_override = capture_override_for_encoder_probe();

#ifdef _WIN32
    // Reuse CUDA interop across this probe's short-lived 10-bit 4:4:4
    // candidates, but release it on every exit when no real encoder needs it.
    // The token itself does not initialize CUDA or create a GPU context.
    const auto nvenc_factory = nvenc::nvenc_dynamic_factory::get();
    const auto cuda_probe_contexts = nvenc_factory ? nvenc_factory->retain_cuda_interop_contexts() : nullptr;
#endif

    const auto configured_output_name = target ? target->output_name : config::video.output_name;
    const bool target_requires_exact_resolution = target && target->policy == probe_target_policy_e::exact;
    const auto configured_display_name = display_device::get_display_name(configured_output_name);
    if (target_requires_exact_resolution && configured_display_name.empty()) {
      last_encoder_probe_result = {
        probe_error_e::no_active_display,
        "The requested display is not connected or active for encoder probing.",
        "Connect or enable the selected display, then try again."
      };
      BOOST_LOG(error) << "Requested output ["sv << configured_output_name
                       << "] could not be resolved for encoder probing"sv;
      return -1;
    }
    auto probe_display_name = configured_display_name;
    if (probe_capture_override) {
      // The Windows implementation enumerates all DXGI capture-ready outputs
      // regardless of memory type, so one pass serves every encoder candidate.
      const auto capture_ready_displays = encoder_list.empty() ?
                                            std::vector<std::string> {} :
                                            platf::display_names(encoder_list.front()->platform_formats->dev_type);
      const bool exact_target_unavailable = target_requires_exact_resolution &&
                                            std::ranges::find(capture_ready_displays, configured_display_name) == capture_ready_displays.end();
      if (exact_target_unavailable) {
        last_encoder_probe_result = {
          probe_error_e::no_active_display,
          "The requested display is not available to the encoder probe capture backend.",
          "Connect or enable the selected display, then try again."
        };
        BOOST_LOG(error) << "Requested output ["sv << configured_output_name
                         << "] is unavailable to temporary capture backend ["sv
                         << *probe_capture_override << "]"sv;
        return -1;
      }
      probe_display_name = select_encoder_probe_display(configured_display_name, capture_ready_displays);
      if (target && target->policy != probe_target_policy_e::backend_autoselect &&
          !configured_output_name.empty() && configured_display_name.empty()) {
        BOOST_LOG(warning) << "Configured output ["sv << configured_output_name
                           << "] could not be resolved for temporary capture backend ["sv
                           << *probe_capture_override
                           << "]; encoder probing will use backend display auto-selection"sv;
      }
      else if (target && target->policy != probe_target_policy_e::backend_autoselect &&
               !configured_display_name.empty() && probe_display_name.empty()) {
        BOOST_LOG(warning) << "Configured output ["sv << configured_display_name
                           << "] is unavailable to temporary capture backend ["sv
                           << *probe_capture_override
                           << "]; encoder probing will use backend display auto-selection"sv;
      }
    }
    else if (target && target->policy == probe_target_policy_e::vdd_compatible && configured_display_name.empty()) {
      last_encoder_probe_result = {
        probe_error_e::no_active_display,
        "The requested display is not connected or active for encoder probing.",
        "Connect or enable the selected display, then try again."
      };
      BOOST_LOG(error) << "Requested output ["sv << configured_output_name
                       << "] could not be resolved for encoder probing"sv;
      return -1;
    }

    encoder_snapshot::probe_fingerprint_t fingerprint;
#ifdef _WIN32
    fingerprint.gpus = platf::gpu_signature();
#endif
    fingerprint.options = options;
    fingerprint.capture_backend = config::video.capture;
    fingerprint.probe_capture = probe_capture_override.value_or(std::string {});
    fingerprint.probe_display = probe_display_name;
    fingerprint.desktop = desktop_facts();
    if (target) {
      // A launch asks for a probe every time. When the GPUs, the options, the capture backend, the probe display and every active display's mode and HDR state
      // are the ones of the last successful probe, its answer stands: nothing the probe measures has changed, and a probe is 1.7 s of driver work (and, before
      // snapshots, a window in which the encoder could be null for a session that was starting).
      const auto verdict = encoder_snapshot::decide_reuse(
        previous != nullptr, previous && (previous->flags & ALWAYS_REPROBE), last_probe, fingerprint);
      if (verdict == encoder_snapshot::reuse_e::reuse) {
        BOOST_LOG(info) << "Reusing the encoder probe result for ["sv << previous->name << "]: GPUs, options, capture backend and display state are unchanged"sv;
        probe_succeeded = true;
        encoder_status_valid.store(true, std::memory_order_release);
        return 0;
      }
      BOOST_LOG(info) << "Probing encoders: "sv << encoder_snapshot::describe(verdict);
    }

    // Restart encoder selection (on the private copies: this changes no flag a running session reads)
    encoder_t *selected = nullptr;
    const auto expect_failure_for = [&](const encoder_t *candidate) {
      return previous && previous->name != candidate->name;
    };
    active_hevc_mode = config::video.hevc_mode;
    active_av1_mode = config::video.av1_mode;
    last_encoder_probe_supported_ref_frames_invalidation = false;

    auto adjust_encoder_constraints = [&](encoder_t *encoder) {
      // If we can't satisfy both the encoder and codec requirement, prefer the encoder over codec support
      if (active_hevc_mode == 3 && !encoder->hevc[encoder_t::DYNAMIC_RANGE]) {
        BOOST_LOG(warning) << "Encoder ["sv << encoder->name << "] does not support HEVC Main10 on this system"sv;
        active_hevc_mode = 0;
      }
      else if (active_hevc_mode == 2 && !encoder->hevc[encoder_t::PASSED]) {
        BOOST_LOG(warning) << "Encoder ["sv << encoder->name << "] does not support HEVC on this system"sv;
        active_hevc_mode = 0;
      }

      if (active_av1_mode == 3 && !encoder->av1[encoder_t::DYNAMIC_RANGE]) {
        BOOST_LOG(warning) << "Encoder ["sv << encoder->name << "] does not support AV1 Main10 on this system"sv;
        active_av1_mode = 0;
      }
      else if (active_av1_mode == 2 && !encoder->av1[encoder_t::PASSED]) {
        BOOST_LOG(warning) << "Encoder ["sv << encoder->name << "] does not support AV1 on this system"sv;
        active_av1_mode = 0;
      }
    };

    if (!config::video.encoder.empty()) {
      // If there is a specific encoder specified, use it if it passes validation
      KITTY_WHILE_LOOP(auto pos = std::begin(encoder_list), pos != std::end(encoder_list), {
        auto encoder = *pos;

        if (encoder->name == config::video.encoder) {
          // Remove the encoder from the list entirely if it fails validation
          if (!validate_encoder(
                *encoder,
                expect_failure_for(encoder),
                probe_capture_override,
                probe_display_name)) {
            pos = encoder_list.erase(pos);
            break;
          }

          // We will return an encoder here even if it fails one of the codec requirements specified by the user
          adjust_encoder_constraints(encoder);

          selected = encoder;
          break;
        }

        pos++;
      });

      if (selected == nullptr) {
        BOOST_LOG(error) << "Couldn't find any working encoder matching ["sv << config::video.encoder << ']';
      }
    }

    BOOST_LOG(info) << "Testing for available encoders - Errors during this phase can be ignored (测试可用编码器 - 此阶段的错误可以忽略)";

    // If we haven't found an encoder yet, but we want one with specific codec support, search for that now.
    if (selected == nullptr && (active_hevc_mode >= 2 || active_av1_mode >= 2)) {
      KITTY_WHILE_LOOP(auto pos = std::begin(encoder_list), pos != std::end(encoder_list), {
        auto encoder = *pos;

        // Remove the encoder from the list entirely if it fails validation
        if (!validate_encoder(
              *encoder,
              expect_failure_for(encoder),
              probe_capture_override,
              probe_display_name)) {
          pos = encoder_list.erase(pos);
          continue;
        }

        // Skip it if it doesn't support the specified codec at all
        if ((active_hevc_mode >= 2 && !encoder->hevc[encoder_t::PASSED]) ||
            (active_av1_mode >= 2 && !encoder->av1[encoder_t::PASSED])) {
          pos++;
          continue;
        }

        // Skip it if it doesn't support HDR on the specified codec
        if ((active_hevc_mode == 3 && !encoder->hevc[encoder_t::DYNAMIC_RANGE]) ||
            (active_av1_mode == 3 && !encoder->av1[encoder_t::DYNAMIC_RANGE])) {
          pos++;
          continue;
        }

        selected = encoder;
        break;
      });

      if (selected == nullptr) {
        BOOST_LOG(error) << "Couldn't find any working encoder that meets HEVC/AV1 requirements"sv;
      }
    }

    // If no encoder was specified or the specified encoder was unusable, keep trying
    // the remaining encoders until we find one that passes validation.
    if (selected == nullptr) {
      KITTY_WHILE_LOOP(auto pos = std::begin(encoder_list), pos != std::end(encoder_list), {
        auto encoder = *pos;

        // If we've used a previous encoder and it's not this one, we expect this encoder to
        // fail to validate. It will use a slightly different order of checks to more quickly
        // eliminate failing encoders.
        if (!validate_encoder(
              *encoder,
              expect_failure_for(encoder),
              probe_capture_override,
              probe_display_name)) {
          pos = encoder_list.erase(pos);
          continue;
        }

        // We will return an encoder here even if it fails one of the codec requirements specified by the user
        adjust_encoder_constraints(encoder);

        selected = encoder;
        break;
      });
    }

    if (selected == nullptr) {
      const auto output_display_name { display_device::get_display_name(configured_output_name) };
      BOOST_LOG(error) << "Unable to find display or encoder during startup."sv;
      if (!config::video.encoder.empty()) {
        last_encoder_probe_result = {
          probe_error_e::configured_encoder_unavailable,
          "The configured video encoder is not available on this system.",
          "Set the video encoder to Auto, update the GPU driver, or choose an encoder supported by the active GPU."
        };
      }
      else if (config::video.hevc_mode >= 2 || config::video.av1_mode >= 2) {
        last_encoder_probe_result = {
          probe_error_e::codec_requirements_unmet,
          "No working encoder satisfies the requested HEVC or AV1 requirements.",
          "Set HEVC/AV1 support to Auto or Disabled, or use H.264 and try again."
        };
      }
      else {
        last_encoder_probe_result = {
          probe_error_e::no_working_encoder,
          "Sunshine could not find a working display capture path and video encoder.",
          "Check that a display is connected or VDD is active, set GPU/display/encoder options to Auto, and update the GPU driver."
        };
      }
      if (!config::video.adapter_name.empty() || !output_display_name.empty()) {
        BOOST_LOG(error) << "Please ensure your manually chosen GPU and monitor are connected and powered on."sv;
      }
      else {
        BOOST_LOG(fatal) << "Please check that a display is connected and powered on."sv;
      }
      return -1;
    }

    BOOST_LOG(info) << "Ignore any errors, Encoder testing completed (忽略任何错误，编码器测试完成)";

    auto &encoder = *selected;

    last_encoder_probe_supported_ref_frames_invalidation = supports_ref_frame_invalidation(
      encoder.name, (encoder.flags & REF_FRAMES_INVALIDATION) != 0, config::video.amd.amd_ltr_frames);
    last_encoder_probe_supported_yuv444_for_codec[0] = encoder.h264[encoder_t::PASSED] &&
                                                       encoder.h264[encoder_t::YUV444];
    last_encoder_probe_supported_yuv444_for_codec[1] = encoder.hevc[encoder_t::PASSED] &&
                                                       encoder.hevc[encoder_t::YUV444];
    last_encoder_probe_supported_yuv444_for_codec[2] = encoder.av1[encoder_t::PASSED] &&
                                                       encoder.av1[encoder_t::YUV444];

    BOOST_LOG(debug) << "------  h264 ------"sv;
    for (int x = 0; x < encoder_t::MAX_FLAGS; ++x) {
      auto flag = (encoder_t::flag_e) x;
      BOOST_LOG(debug) << encoder_t::from_flag(flag) << (encoder.h264[flag] ? ": supported"sv : ": unsupported"sv);
    }
    BOOST_LOG(debug) << "-------------------"sv;
    BOOST_LOG(info) << "Found H.264 encoder: "sv << encoder.h264.name << " ["sv << encoder.name << ']';

    if (encoder.hevc[encoder_t::PASSED]) {
      BOOST_LOG(debug) << "------  hevc ------"sv;
      for (int x = 0; x < encoder_t::MAX_FLAGS; ++x) {
        auto flag = (encoder_t::flag_e) x;
        BOOST_LOG(debug) << encoder_t::from_flag(flag) << (encoder.hevc[flag] ? ": supported"sv : ": unsupported"sv);
      }
      BOOST_LOG(debug) << "-------------------"sv;

      BOOST_LOG(info) << "Found HEVC encoder: "sv << encoder.hevc.name << " ["sv << encoder.name << ']';
    }

    if (encoder.av1[encoder_t::PASSED]) {
      BOOST_LOG(debug) << "------  av1 ------"sv;
      for (int x = 0; x < encoder_t::MAX_FLAGS; ++x) {
        auto flag = (encoder_t::flag_e) x;
        BOOST_LOG(debug) << encoder_t::from_flag(flag) << (encoder.av1[flag] ? ": supported"sv : ": unsupported"sv);
      }
      BOOST_LOG(debug) << "-------------------"sv;

      BOOST_LOG(info) << "Found AV1 encoder: "sv << encoder.av1.name << " ["sv << encoder.name << ']';
    }

    if (active_hevc_mode == 0) {
      active_hevc_mode = encoder.hevc[encoder_t::PASSED] ? (encoder.hevc[encoder_t::DYNAMIC_RANGE] ? 3 : 2) : 1;
    }

    if (active_av1_mode == 0) {
      active_av1_mode = encoder.av1[encoder_t::PASSED] ? (encoder.av1[encoder_t::DYNAMIC_RANGE] ? 3 : 2) : 1;
    }

    // One swap makes the result visible to every session that starts from now on; sessions already running keep the snapshot they took.
    chosen_encoder_slot.publish(std::make_shared<const encoder_t>(encoder));
    probe_memo.remember(std::move(fingerprint));
    probe_succeeded = true;
    encoder_status_valid.store(true, std::memory_order_release);

    return 0;
  }

  // Linux only declaration
  typedef int (*vaapi_init_avcodec_hardware_input_buffer_fn)(platf::avcodec_encode_device_t *encode_device, AVBufferRef **hw_device_buf);

  util::Either<avcodec_buffer_t, int>
  vaapi_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *encode_device) {
    avcodec_buffer_t hw_device_buf;

    // If an egl hwdevice
    if (encode_device->data) {
      if (((vaapi_init_avcodec_hardware_input_buffer_fn) encode_device->data)(encode_device, &hw_device_buf)) {
        return -1;
      }

      return hw_device_buf;
    }

    auto render_device = config::video.adapter_name.empty() ? nullptr : config::video.adapter_name.c_str();

    auto status = av_hwdevice_ctx_create(&hw_device_buf, AV_HWDEVICE_TYPE_VAAPI, render_device, nullptr, 0);
    if (status < 0) {
      char string[AV_ERROR_MAX_STRING_SIZE];
      BOOST_LOG(error) << "Failed to create a VAAPI device: "sv << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status);
      return -1;
    }

    return hw_device_buf;
  }

  util::Either<avcodec_buffer_t, int>
  cuda_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *encode_device) {
    avcodec_buffer_t hw_device_buf;

    auto status = av_hwdevice_ctx_create(&hw_device_buf, AV_HWDEVICE_TYPE_CUDA, nullptr, nullptr, 1 /* AV_CUDA_USE_PRIMARY_CONTEXT */);
    if (status < 0) {
      char string[AV_ERROR_MAX_STRING_SIZE];
      BOOST_LOG(error) << "Failed to create a CUDA device: "sv << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status);
      return -1;
    }

    return hw_device_buf;
  }

  util::Either<avcodec_buffer_t, int>
  vt_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *encode_device) {
    avcodec_buffer_t hw_device_buf;

    auto status = av_hwdevice_ctx_create(&hw_device_buf, AV_HWDEVICE_TYPE_VIDEOTOOLBOX, nullptr, nullptr, 0);
    if (status < 0) {
      char string[AV_ERROR_MAX_STRING_SIZE];
      BOOST_LOG(error) << "Failed to create a VideoToolbox device: "sv << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status);
      return -1;
    }

    return hw_device_buf;
  }

  util::Either<avcodec_buffer_t, int>
  vulkan_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *encode_device) {
    avcodec_buffer_t hw_device_buf;

    auto status = av_hwdevice_ctx_create(&hw_device_buf, AV_HWDEVICE_TYPE_VULKAN, nullptr, nullptr, 0);
    if (status < 0) {
      char string[AV_ERROR_MAX_STRING_SIZE];
      BOOST_LOG(error) << "Failed to create a Vulkan device: "sv << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status);
      return -1;
    }

    return hw_device_buf;
  }

#ifdef _WIN32
}

void
do_nothing(void *) {}

namespace video {
  util::Either<avcodec_buffer_t, int>
  dxgi_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *encode_device) {
    avcodec_buffer_t ctx_buf { av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA) };
    auto ctx = (AVD3D11VADeviceContext *) ((AVHWDeviceContext *) ctx_buf->data)->hwctx;

    std::fill_n((std::uint8_t *) ctx, sizeof(AVD3D11VADeviceContext), 0);

    auto device = (ID3D11Device *) encode_device->data;

    device->AddRef();
    ctx->device = device;

    ctx->lock_ctx = (void *) 1;
    ctx->lock = do_nothing;
    ctx->unlock = do_nothing;

    auto err = av_hwdevice_ctx_init(ctx_buf.get());
    if (err) {
      char err_str[AV_ERROR_MAX_STRING_SIZE] { 0 };
      BOOST_LOG(error) << "Failed to create FFMpeg hardware device context: "sv << av_make_error_string(err_str, AV_ERROR_MAX_STRING_SIZE, err);

      return err;
    }

    return ctx_buf;
  }
#endif

  int
  start_capture_async(capture_thread_async_ctx_t &capture_thread_ctx) {
    capture_thread_ctx.encoder_hold = current_encoder();
    if (!capture_thread_ctx.encoder_hold) {
      BOOST_LOG(error) << "No encoder has been chosen, the capture thread is not started"sv;
      return -1;
    }
    capture_thread_ctx.encoder_p = capture_thread_ctx.encoder_hold.get();
    capture_thread_ctx.reinit_event.reset();
    capture_thread_ctx.force_system_capture.store(false, std::memory_order_release);

    capture_thread_ctx.capture_ctx_queue = std::make_shared<safe::queue_t<capture_ctx_t>>(30);

    capture_thread_ctx.capture_thread = std::thread {
      captureThread,
      capture_thread_ctx.capture_ctx_queue,
      std::ref(capture_thread_ctx.display_wp),
      std::ref(capture_thread_ctx.reinit_event),
      std::ref(capture_thread_ctx.force_system_capture),
      std::ref(capture_thread_ctx.capture_policy),
      std::ref(*capture_thread_ctx.encoder_p)
    };

    return 0;
  }
  void
  end_capture_async(capture_thread_async_ctx_t &capture_thread_ctx) {
    capture_thread_ctx.capture_ctx_queue->stop();

    capture_thread_ctx.capture_thread.join();
  }

  int
  start_capture_sync(capture_thread_sync_ctx_t &ctx) {
    std::thread { &captureThreadSync }.detach();
    return 0;
  }
  void
  end_capture_sync(capture_thread_sync_ctx_t &ctx) {}

  platf::mem_type_e
  map_base_dev_type(AVHWDeviceType type) {
    switch (type) {
      case AV_HWDEVICE_TYPE_D3D11VA:
        return platf::mem_type_e::dxgi;
      case AV_HWDEVICE_TYPE_VAAPI:
        return platf::mem_type_e::vaapi;
      case AV_HWDEVICE_TYPE_CUDA:
        return platf::mem_type_e::cuda;
      case AV_HWDEVICE_TYPE_NONE:
        return platf::mem_type_e::system;
      case AV_HWDEVICE_TYPE_VIDEOTOOLBOX:
        return platf::mem_type_e::videotoolbox;
      case AV_HWDEVICE_TYPE_VULKAN:
        return platf::mem_type_e::vulkan;
      default:
        return platf::mem_type_e::unknown;
    }

    return platf::mem_type_e::unknown;
  }

  platf::pix_fmt_e
  map_pix_fmt(AVPixelFormat fmt) {
    switch (fmt) {
      case AV_PIX_FMT_VUYX:
        return platf::pix_fmt_e::ayuv;
      case AV_PIX_FMT_XV30:
        return platf::pix_fmt_e::y410;
      case AV_PIX_FMT_YUV420P10:
        return platf::pix_fmt_e::yuv420p10;
      case AV_PIX_FMT_YUV420P:
        return platf::pix_fmt_e::yuv420p;
      case AV_PIX_FMT_NV12:
        return platf::pix_fmt_e::nv12;
      case AV_PIX_FMT_P010:
        return platf::pix_fmt_e::p010;
      default:
        return platf::pix_fmt_e::unknown;
    }

    return platf::pix_fmt_e::unknown;
  }

}  // namespace video
