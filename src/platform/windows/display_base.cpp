/**
 * @file src/platform/windows/display_base.cpp
 * @brief Definitions for the Windows display base code.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <initguid.h>
#include <iterator>
#include <map>
#include <mutex>
#include <thread>

#include <boost/algorithm/string/join.hpp>
#include <boost/process/v1.hpp>

#include <MinHook.h>

// We have to include boost/process/v1.hpp before display.h due to WinSock.h,
// but that prevents the definition of NTSTATUS so we must define it ourself.
typedef long NTSTATUS;

// Definition from the WDK's d3dkmthk.h
typedef enum _D3DKMT_GPU_PREFERENCE_QUERY_STATE: DWORD {
  D3DKMT_GPU_PREFERENCE_STATE_UNINITIALIZED,  ///< The GPU preference isn't initialized.
  D3DKMT_GPU_PREFERENCE_STATE_HIGH_PERFORMANCE,  ///< The highest performing GPU is preferred.
  D3DKMT_GPU_PREFERENCE_STATE_MINIMUM_POWER,  ///< The minimum-powered GPU is preferred.
  D3DKMT_GPU_PREFERENCE_STATE_UNSPECIFIED,  ///< A GPU preference isn't specified.
  D3DKMT_GPU_PREFERENCE_STATE_NOT_FOUND,  ///< A GPU preference isn't found.
  D3DKMT_GPU_PREFERENCE_STATE_USER_SPECIFIED_GPU  ///< A specific GPU is preferred.
} D3DKMT_GPU_PREFERENCE_QUERY_STATE;

#include "display.h"
#include "vdd_capture_policy.h"
#include "display_device/windows_utils.h"
#include "misc.h"
#include "src/config.h"
#include "src/cursor_channel.h"
#include "src/display_device/display_device.h"
#include "src/globals.h"
#include "src/logging.h"
#include "src/platform/common.h"
#include "src/streaming/client_framerate.h"
#include "src/video.h"

namespace platf {
  using namespace std::literals;
}
namespace platf::dxgi {
  namespace bp = boost::process::v1;

  namespace {
    std::atomic<std::uint64_t> next_capture_source_generation { 1 };

    // The outputs the live capture instances have open, counted by device name: a session and a probe can hold
    // the same output at once, and a probe instance registers on its own, so it never touches the registration of a
    // running capture. display_names() uses this to keep an output in the enumeration when a second
    // DuplicateOutput() test on it fails.
    std::mutex captured_display_mutex;
    std::map<std::wstring, std::size_t> captured_display_counts;

    void
    note_capture_started(const std::wstring &name) {
      if (name.empty()) return;
      std::lock_guard lock { captured_display_mutex };
      ++captured_display_counts[name];
    }

    void
    note_capture_ended(const std::wstring &name) {
      if (name.empty()) return;
      std::lock_guard lock { captured_display_mutex };
      if (auto it = captured_display_counts.find(name); it != captured_display_counts.end() && --it->second == 0) {
        captured_display_counts.erase(it);
      }
    }

    bool
    is_captured_display_device_name(const std::wstring &name) {
      std::lock_guard lock { captured_display_mutex };
      return !name.empty() && captured_display_counts.contains(name);
    }

    std::optional<bool>
    query_advanced_color_enabled(const std::wstring &device_name) {
      UINT32 path_count = 0;
      UINT32 mode_count = 0;
      for (int attempt = 0; attempt < 3; ++attempt) {
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) != ERROR_SUCCESS ||
            path_count == 0) {
          return std::nullopt;
        }
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
        const auto status = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(),
          &mode_count, modes.data(), nullptr);
        if (status == ERROR_INSUFFICIENT_BUFFER) {
          continue;
        }
        if (status != ERROR_SUCCESS) {
          return std::nullopt;
        }
        paths.resize(path_count);
        for (const auto &path : paths) {
          DISPLAYCONFIG_SOURCE_DEVICE_NAME source_name {};
          source_name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
          source_name.header.size = sizeof(source_name);
          source_name.header.adapterId = path.sourceInfo.adapterId;
          source_name.header.id = path.sourceInfo.id;
          if (DisplayConfigGetDeviceInfo(&source_name.header) != ERROR_SUCCESS ||
              _wcsicmp(device_name.c_str(), source_name.viewGdiDeviceName) != 0) {
            continue;
          }
          DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO color_info {};
          color_info.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO;
          color_info.header.size = sizeof(color_info);
          color_info.header.adapterId = path.targetInfo.adapterId;
          color_info.header.id = path.targetInfo.id;
          if (DisplayConfigGetDeviceInfo(&color_info.header) == ERROR_SUCCESS) {
            // This flag intentionally covers both SDR ACM and HDR. Do not use
            // it as an HDR-only flag: both use linear scRGB FP16 composition.
            return color_info.advancedColorEnabled != 0;
          }
          return std::nullopt;
        }
        return std::nullopt;
      }
      return std::nullopt;
    }
  }

  /**
   * DDAPI-specific initialization goes here.
   */
  int
  duplication_t::init(display_base_t *display, const ::video::config_t &config) {
    HRESULT status;

    frame_counter = display->frame_rate_source();
    frame_counter->kind.store(perf::capture_source_kind_e::dxgi_updates, std::memory_order_relaxed);

    // Capture format will be determined from the first call to AcquireNextFrame()
    display->capture_format = DXGI_FORMAT_UNKNOWN;

    // FIXME: Duplicate output on RX580 in combination with DOOM (2016) --> BSOD
    {
      // IDXGIOutput5 is optional, but can provide improved performance and wide color support
      dxgi::output5_t output5 {};
      status = display->output->QueryInterface(IID_IDXGIOutput5, (void **) &output5);
      if (SUCCEEDED(status)) {
        // Ask the display implementation which formats it supports
        auto supported_formats = display->get_supported_capture_formats();
        if (supported_formats.empty()) {
          BOOST_LOG(warning) << "No compatible capture formats for this encoder"sv;
          return -1;
        }

        // We try this twice, in case we still get an error on reinitialization
        for (int x = 0; x < 2; ++x) {
          // Ensure we can duplicate the current display
          syncThreadDesktop();

          status = output5->DuplicateOutput1((IUnknown *) display->device.get(), 0, supported_formats.size(), supported_formats.data(), &dup);
          if (SUCCEEDED(status)) {
            break;
          }
          std::this_thread::sleep_for(200ms);
        }

        // We don't retry with DuplicateOutput() because we can hit this codepath when we're racing
        // with mode changes and we don't want to accidentally fall back to suboptimal capture if
        // we get unlucky and succeed below.
        if (FAILED(status)) {
          BOOST_LOG(warning) << "DuplicateOutput1 Failed [0x"sv << util::hex(status).to_string_view() << ']';
          return -1;
        }
      }
      else {
        BOOST_LOG(warning) << "IDXGIOutput5 is not supported by your OS. Capture performance may be reduced."sv;

        dxgi::output1_t output1 {};
        status = display->output->QueryInterface(IID_IDXGIOutput1, (void **) &output1);
        if (FAILED(status)) {
          BOOST_LOG(error) << "Failed to query IDXGIOutput1 from the output"sv;
          return -1;
        }

        for (int x = 0; x < 2; ++x) {
          // Ensure we can duplicate the current display
          syncThreadDesktop();

          status = output1->DuplicateOutput((IUnknown *) display->device.get(), &dup);
          if (SUCCEEDED(status)) {
            break;
          }
          std::this_thread::sleep_for(200ms);
        }

        if (FAILED(status)) {
          BOOST_LOG(error) << "DuplicateOutput Failed [0x"sv << util::hex(status).to_string_view() << ']';
          return -1;
        }
      }
    }

    DXGI_OUTDUPL_DESC dup_desc;
    dup->GetDesc(&dup_desc);

    display->display_refresh_rate = dup_desc.ModeDesc.RefreshRate;
    double display_refresh_rate_decimal = (double) display->display_refresh_rate.Numerator / display->display_refresh_rate.Denominator;

    BOOST_LOG(info) << "Desktop resolution ["sv << dup_desc.ModeDesc.Width << 'x' << dup_desc.ModeDesc.Height << ']'
                    << ", Desktop format ["sv << display->dxgi_format_to_string(dup_desc.ModeDesc.Format) << ']'
                    << ", Display refresh rate [" << display_refresh_rate_decimal << "Hz]"
                    << ", Requested frame rate [" << display->client_frame_rate << "fps]";
    display->display_refresh_rate_rounded = lround(display_refresh_rate_decimal);
    return 0;
  }

  capture_e
  duplication_t::next_frame(DXGI_OUTDUPL_FRAME_INFO &frame_info, std::chrono::milliseconds timeout, resource_t::pointer *res_p) {
    auto capture_status = release_frame();
    if (capture_status != capture_e::ok) {
      return capture_status;
    }

    const auto source_collection_epoch = perf::frame_rate_collection_epoch();
    auto status = dup->AcquireNextFrame(timeout.count(), &frame_info, res_p);

    if (SUCCEEDED(status) && frame_counter && frame_info.LastPresentTime.QuadPart != 0) {
      // DXGI may coalesce several desktop updates into the returned surface.
      // Pointer-only notifications do not count as source image updates.
      frame_counter->record(std::max<UINT>(1, frame_info.AccumulatedFrames), source_collection_epoch);
    }

    switch (status) {
      case S_OK:
        // ProtectedContentMaskedOut seems to semi-randomly be TRUE or FALSE even when protected content
        // is on screen the whole time, so we can't just print when it changes. Instead we'll keep track
        // of the last time we printed the warning and print another if we haven't printed one recently.
        if (frame_info.ProtectedContentMaskedOut && std::chrono::steady_clock::now() > last_protected_content_warning_time + 10s) {
          BOOST_LOG(warning) << "Windows is currently blocking DRM-protected content from capture. You may see black regions where this content would be."sv;
          last_protected_content_warning_time = std::chrono::steady_clock::now();
        }

        has_frame = true;
        return capture_e::ok;
      case DXGI_ERROR_WAIT_TIMEOUT:
        return capture_e::timeout;
      case WAIT_ABANDONED:
      case DXGI_ERROR_ACCESS_LOST:
      case DXGI_ERROR_ACCESS_DENIED:
        return capture_e::reinit;
      case DXGI_ERROR_DEVICE_REMOVED:
      case DXGI_ERROR_DEVICE_RESET:
        BOOST_LOG(error) << "D3D11 device lost during AcquireNextFrame [0x"sv << util::hex(status).to_string_view() << "], requesting reinit"sv;
        return capture_e::reinit;
      default:
        BOOST_LOG(error) << "Couldn't acquire next frame [0x"sv << util::hex(status).to_string_view();
        return capture_e::error;
    }
  }

  capture_e
  duplication_t::update_cursor(const DXGI_OUTDUPL_FRAME_INFO &frame_info,
                               bool &shape_updated) {
    shape_updated = false;
    if (frame_info.PointerShapeBufferSize > 0) {
      std::vector<std::uint8_t> img_data(frame_info.PointerShapeBufferSize);
      DXGI_OUTDUPL_POINTER_SHAPE_INFO shape_info {};
      UINT actual_size = 0;
      const auto status = dup->GetFramePointerShape(
        static_cast<UINT>(img_data.size()),
        img_data.data(),
        &actual_size,
        &shape_info
      );
      if (FAILED(status) || actual_size > img_data.size()) {
        BOOST_LOG(error) << "Failed to get new pointer shape [0x"sv
                         << util::hex(status).to_string_view() << ']';
        return capture_e::error;
      }

      img_data.resize(actual_size);
      cursor.img_data = std::move(img_data);
      cursor.shape_info = shape_info;
      do {
        ++cursor.shape_id;
      } while (cursor.shape_id == 0);
      shape_updated = true;
    }

    if (frame_info.LastMouseUpdateTime.QuadPart) {
      cursor.x = frame_info.PointerPosition.Position.x;
      cursor.y = frame_info.PointerPosition.Position.y;
      cursor.visible = frame_info.PointerPosition.Visible;
    }
    return capture_e::ok;
  }

  capture_e
  duplication_t::reset(dup_t::pointer dup_p) {
    auto capture_status = release_frame();

    dup.reset(dup_p);

    return capture_status;
  }

  capture_e
  duplication_t::release_frame() {
    if (!has_frame) {
      return capture_e::ok;
    }

    auto status = dup->ReleaseFrame();
    has_frame = false;
    switch (status) {
      case S_OK:
        return capture_e::ok;

      case DXGI_ERROR_INVALID_CALL:
        BOOST_LOG(warning) << "Duplication frame already released";
        return capture_e::ok;

      case DXGI_ERROR_ACCESS_LOST:
        return capture_e::reinit;

      case DXGI_ERROR_DEVICE_REMOVED:
      case DXGI_ERROR_DEVICE_RESET:
        BOOST_LOG(error) << "D3D11 device lost during ReleaseFrame [0x"sv << util::hex(status).to_string_view() << "], requesting reinit"sv;
        return capture_e::reinit;

      default:
        BOOST_LOG(error) << "Error while releasing duplication frame [0x"sv << util::hex(status).to_string_view();
        return capture_e::error;
    }
  }

  duplication_t::~duplication_t() {
    release_frame();
  }

  capture_e
  display_base_t::capture(const push_captured_image_cb_t &push_captured_image_cb, const pull_free_image_cb_t &pull_free_image_cb, bool *cursor) {
    auto adjust_client_frame_rate = [&]() -> DXGI_RATIONAL {
      double requested_fps = static_cast<double>(client_frame_rate_rational.Numerator) / client_frame_rate_rational.Denominator;

      // Check if client requested an NTSC framerate (denominator is 1001)
      bool is_ntsc_request = (client_frame_rate_rational.Denominator == 1001);

      // Adjust capture frame interval when display refresh rate is not integral but very close to requested fps.
      if (display_refresh_rate.Denominator > 1) {
        double display_fps = static_cast<double>(display_refresh_rate.Numerator) / display_refresh_rate.Denominator;

        // Check if display refresh rate matches the requested NTSC framerate pattern
        // For example, client requests 60000/1001 (59.94fps), display is 59940/1000 (59.94fps)
        if (is_ntsc_request) {
          // Check if display refresh rate is close to the requested NTSC rate
          double ratio = display_fps / requested_fps;
          if (ratio > 0.999 && ratio < 1.001) {
            // Display matches requested NTSC rate, use display refresh rate for perfect sync
            BOOST_LOG(info) << "Display refresh rate (" << display_fps << "fps) matches NTSC request ("
                            << requested_fps << "fps), using display timing for capture";
            return display_refresh_rate;
          }
          // Check if display is a multiple of the requested rate (e.g., 120Hz display, 60fps request)
          int multiplier = static_cast<int>(std::round(display_fps / requested_fps));
          if (multiplier > 1) {
            double expected = requested_fps * multiplier;
            if (std::abs(display_fps - expected) / expected < 0.001) {
              // Display is a clean multiple, adjust the NTSC rate
              DXGI_RATIONAL adjusted = { display_refresh_rate.Numerator, display_refresh_rate.Denominator * static_cast<UINT>(multiplier) };
              double adjusted_fps = static_cast<double>(adjusted.Numerator) / adjusted.Denominator;
              BOOST_LOG(info) << "Adjusted NTSC capture rate from " << requested_fps << "fps to "
                              << adjusted_fps << "fps to match display (" << display_fps << "fps / " << multiplier << ")";
              return adjusted;
            }
          }
        }

        // Original logic for non-NTSC rates
        DXGI_RATIONAL candidate = display_refresh_rate;
        if (client_frame_rate % display_refresh_rate_rounded == 0) {
          candidate.Numerator *= client_frame_rate / display_refresh_rate_rounded;
        }
        else if (display_refresh_rate_rounded % client_frame_rate == 0) {
          candidate.Denominator *= display_refresh_rate_rounded / client_frame_rate;
        }
        double candidate_rate = static_cast<double>(candidate.Numerator) / candidate.Denominator;
        // Can only decrease requested fps, otherwise client may start accumulating frames and suffer increased latency.
        if (requested_fps > candidate_rate && candidate_rate / requested_fps > 0.99) {
          BOOST_LOG(info) << "Adjusted capture rate to " << candidate_rate << "fps to better match display";
          return candidate;
        }
      }

      // Use the client's requested fractional framerate directly
      return client_frame_rate_rational;
    };

    DXGI_RATIONAL client_frame_rate_adjusted = adjust_client_frame_rate();
    if (client_frame_rate_adjusted.Numerator == 0 || client_frame_rate_adjusted.Denominator == 0) {
      // the pacing below divides by the numerator; never run it with a rate that is not a number
      BOOST_LOG(warning) << "Capture rate " << client_frame_rate_adjusted.Numerator << '/' << client_frame_rate_adjusted.Denominator
                         << " is not usable, pacing at " << client_frame_rate << " fps";
      client_frame_rate_adjusted = { static_cast<UINT>(client_frame_rate), 1 };
    }
    std::optional<std::chrono::steady_clock::time_point> frame_pacing_group_start;
    uint32_t frame_pacing_group_frames = 0;

    // Keep the display awake during capture. If the display goes to sleep during
    // capture, best case is that capture stops until it powers back on. However,
    // worst case it will trigger us to reinit DD, waking the display back up in
    // a neverending cycle of waking and sleeping the display of an idle machine.
    SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED);
    auto clear_display_required = util::fail_guard([]() {
      SetThreadExecutionState(ES_CONTINUOUS);
    });

    sleep_overshoot_logger.reset();

    while (true) {
      // Check independently of FrameReady, including on a static lock screen.
      if (streaming::display_mode_gate.pending()) {
        BOOST_LOG(info) << "[Display Deferred Retry] Releasing capture before mode change";
        return capture_e::reinit;
      }

      // This will return false if the HDR state changes or for any number of other
      // display or GPU changes. We should reinit to examine the updated state of
      // the display subsystem. It is recommended to call this once per frame.
      if (!factory->IsCurrent()) {
        return platf::capture_e::reinit;
      }

      // Check for HDR metadata changes periodically
      if (const auto now = std::chrono::steady_clock::now(); now - last_hdr_check_time >= hdr_check_interval) {
        last_hdr_check_time = now;

        if (is_hdr()) {
          SS_HDR_METADATA current_metadata;
          if (get_hdr_metadata(current_metadata)) {
            if (hlg_baseline.changed(current_metadata.maxDisplayLuminance)) {
              BOOST_LOG(info) << "HLG capture peak changed since encoder setup, reinitializing capture at "
                              << current_metadata.maxDisplayLuminance << " nits";
              return capture_e::reinit;
            }
            if (!cached_hdr_metadata) {
              // First check, cache the metadata
              cached_hdr_metadata = current_metadata;
            }
            else if (cached_hdr_metadata->maxDisplayLuminance != current_metadata.maxDisplayLuminance ||
                     cached_hdr_metadata->minDisplayLuminance != current_metadata.minDisplayLuminance ||
                     cached_hdr_metadata->maxFullFrameLuminance != current_metadata.maxFullFrameLuminance) {
              // HDR metadata changed
              BOOST_LOG(info) << "HDR metadata changed, reinitializing capture";
              cached_hdr_metadata = current_metadata;
              return capture_e::reinit;
            }
          }
        }
        else if (cached_hdr_metadata) {
          // Not in HDR mode, clear cache
          cached_hdr_metadata.reset();
        }
      }

      platf::capture_e status = capture_e::ok;
      std::shared_ptr<img_t> img_out;

      // Try to continue frame pacing group, snapshot() is called with zero timeout after waiting for client frame interval
      if (frame_pacing_group_start) {
        const uint32_t seconds = (uint64_t) frame_pacing_group_frames * client_frame_rate_adjusted.Denominator / client_frame_rate_adjusted.Numerator;
        const uint32_t remainder = (uint64_t) frame_pacing_group_frames * client_frame_rate_adjusted.Denominator % client_frame_rate_adjusted.Numerator;
        const auto sleep_target = *frame_pacing_group_start +
                                  std::chrono::nanoseconds(1s) * seconds +
                                  std::chrono::nanoseconds(1s) * remainder / client_frame_rate_adjusted.Numerator;
        const auto sleep_period = sleep_target - std::chrono::steady_clock::now();

        if (sleep_period <= 0ns) {
          // We missed next frame time, invalidating current frame pacing group
          frame_pacing_group_start = std::nullopt;
          frame_pacing_group_frames = 0;
          status = capture_e::timeout;
        }
        else {
          timer->sleep_for(sleep_period);
          sleep_overshoot_logger.first_point(sleep_target);
          sleep_overshoot_logger.second_point_now_and_log();

          // Try with 0ms timeout first (non-blocking check)
          status = snapshot(pull_free_image_cb, img_out, 0ms, *cursor);

          // If 0ms timeout failed but we're very close to the target time, try once more with a small timeout
          // This helps catch frames that arrive slightly early or late due to timing variations
          if (status == capture_e::timeout) {
            const auto time_since_target = std::chrono::steady_clock::now() - sleep_target;
            // If we're within 2ms of the target time, try one more time with a small timeout
            if (time_since_target < 2ms && time_since_target > -2ms) {
              status = snapshot(pull_free_image_cb, img_out, 2ms, *cursor);
            }
          }

          if (status == capture_e::ok && img_out) {
            frame_pacing_group_frames += 1;
          }
          else {
            frame_pacing_group_start = std::nullopt;
            frame_pacing_group_frames = 0;
          }
        }
      }

      // Start new frame pacing group if necessary, snapshot() is called with non-zero timeout
      if (status == capture_e::timeout || (status == capture_e::ok && !frame_pacing_group_start)) {
        // Optimization: Use short timeout polling instead of long timeout to reduce lock contention.
        // The D3D11 device is protected by an unfair lock that is held the entire time that
        // IDXGIOutputDuplication::AcquireNextFrame() is running. Using short timeouts based on
        // display refresh rate allows us to release the lock more frequently, giving the encoding
        // thread opportunities to acquire it for operations like creating dummy images or initializing shared state.
        // This prevents encoder reinitialization from taking several seconds due to lock starvation.
        //
        // Calculate optimal short timeout based on display refresh rate (aim for ~half a frame interval)
        // This ensures we poll frequently enough to catch frames quickly while still releasing the lock regularly.
        auto short_timeout = std::chrono::milliseconds(16);  // Default to ~60fps frame interval
        if (display_refresh_rate_rounded > 0) {
          // Calculate half a frame interval in milliseconds, with minimum of 4ms and maximum of 16ms
          auto frame_interval_ms = 1000.0 / display_refresh_rate_rounded;
          short_timeout = std::chrono::milliseconds(std::max(4, std::min(16, static_cast<int>(frame_interval_ms / 2))));
        }
        constexpr auto max_total_timeout = 200ms;
        const auto max_attempts = static_cast<int>((max_total_timeout.count() + short_timeout.count() - 1) / short_timeout.count());

        status = capture_e::timeout;
        for (int attempt = 0; attempt < max_attempts && status == capture_e::timeout; ++attempt) {
          status = snapshot(pull_free_image_cb, img_out, short_timeout, *cursor);

          // If we got a frame or error, break immediately
          if (status != capture_e::timeout) {
            break;
          }

          // Release the snapshot to free the lock before next attempt
          // This gives encoding thread a chance to acquire the device lock
          release_snapshot();

          // Small sleep to yield CPU and allow encoding thread to run
          if (attempt < max_attempts - 1) {
            std::this_thread::sleep_for(1ms);
          }
        }

        if (status == capture_e::ok && img_out) {
          frame_pacing_group_start = img_out->frame_timestamp;

          if (!frame_pacing_group_start) {
            BOOST_LOG(warning) << "snapshot() provided image without timestamp";
            frame_pacing_group_start = std::chrono::steady_clock::now();
          }

          frame_pacing_group_frames = 1;
        }
      }

      if (status == capture_e::ok && img_out) {
        // Keep the encoder-ready time separate from the producer's presentation
        // timestamp: the former measures host processing, while the latter drives RTP PTS.
        if (!img_out->pipeline_trace) {
          img_out->pipeline_trace.emplace();
        }
        img_out->pipeline_trace->capture_ready = std::chrono::steady_clock::now();
      }

      switch (status) {
        case platf::capture_e::reinit:
        case platf::capture_e::error:
        case platf::capture_e::interrupted:
          return status;
        case platf::capture_e::timeout:
          if (!push_captured_image_cb(std::move(img_out), false)) {
            return capture_e::ok;
          }
          break;
        case platf::capture_e::ok:
          if (!push_captured_image_cb(std::move(img_out), true)) {
            return capture_e::ok;
          }
          break;
        default:
          BOOST_LOG(error) << "Unrecognized capture status ["sv << (int) status << ']';
          return status;
      }

      status = release_snapshot();
      if (status != platf::capture_e::ok) {
        return status;
      }
    }

    return capture_e::ok;
  }

  /**
   * @brief Tests to determine if the Desktop Duplication API can capture the given output.
   * @details When testing for enumeration only, we avoid resyncing the thread desktop.
   * @param adapter The DXGI adapter to use for capture.
   * @param output The DXGI output to capture.
   * @param enumeration_only Specifies whether this test is occurring for display enumeration.
   */
  bool
  test_dxgi_duplication(adapter_t &adapter, output_t &output, bool enumeration_only) {
    D3D_FEATURE_LEVEL featureLevels[] {
      D3D_FEATURE_LEVEL_11_1,
      D3D_FEATURE_LEVEL_11_0,
      D3D_FEATURE_LEVEL_10_1,
      D3D_FEATURE_LEVEL_10_0,
      D3D_FEATURE_LEVEL_9_3,
      D3D_FEATURE_LEVEL_9_2,
      D3D_FEATURE_LEVEL_9_1
    };

    device_t device;
    auto status = D3D11CreateDevice(
      adapter.get(),
      D3D_DRIVER_TYPE_UNKNOWN,
      nullptr,
      D3D11_CREATE_DEVICE_FLAGS,
      featureLevels, sizeof(featureLevels) / sizeof(D3D_FEATURE_LEVEL),
      D3D11_SDK_VERSION,
      &device,
      nullptr,
      nullptr);
    if (FAILED(status)) {
      BOOST_LOG(error) << "Failed to create D3D11 device for DD test [0x"sv << util::hex(status).to_string_view() << ']';
      return false;
    }

    output1_t output1;
    status = output->QueryInterface(IID_IDXGIOutput1, (void **) &output1);
    if (FAILED(status)) {
      BOOST_LOG(error) << "Failed to query IDXGIOutput1 from the output"sv;
      return false;
    }

    // Check if we can use the Desktop Duplication API on this output
    for (int x = 0; x < 2; ++x) {
      dup_t dup;

      // Only resynchronize the thread desktop when not enumerating displays.
      // During enumeration, the caller will do this only once to ensure
      // a consistent view of available outputs.
      if (!enumeration_only) {
        syncThreadDesktop();
      }

      status = output1->DuplicateOutput((IUnknown *) device.get(), &dup);
      if (SUCCEEDED(status)) {
        return true;
      }

      // If we're not resyncing the thread desktop and we don't have permission to
      // capture the current desktop, just bail immediately. Retrying won't help.
      if (enumeration_only && status == E_ACCESSDENIED) {
        break;
      }
      else {
        std::this_thread::sleep_for(200ms);
      }
    }

    BOOST_LOG(error) << "DuplicateOutput() test failed [0x"sv << util::hex(status).to_string_view() << ']';
    return false;
  }

  /**
   * @brief Hook for NtGdiDdDDIGetCachedHybridQueryValue() from win32u.dll.
   * @param gpuPreference A pointer to the location where the preference will be written.
   * @return Always STATUS_SUCCESS if valid arguments are provided.
   */
  NTSTATUS
  __stdcall NtGdiDdDDIGetCachedHybridQueryValueHook(D3DKMT_GPU_PREFERENCE_QUERY_STATE *gpuPreference) {
    // By faking a cached GPU preference state of D3DKMT_GPU_PREFERENCE_STATE_UNSPECIFIED, this will
    // prevent DXGI from performing the normal GPU preference resolution that looks at the registry,
    // power settings, and the hybrid adapter DDI interface to pick a GPU. Instead, we will not be
    // bound to any specific GPU. This will prevent DXGI from performing output reparenting (moving
    // outputs from their true location to the render GPU), which breaks DDA.
    if (gpuPreference) {
      *gpuPreference = D3DKMT_GPU_PREFERENCE_STATE_UNSPECIFIED;
      return 0;  // STATUS_SUCCESS
    }
    else {
      return STATUS_INVALID_PARAMETER;
    }
  }

  int
  display_base_t::init(const ::video::config_t &config, const std::string &display_name) {
    static std::once_flag windows_cpp_once_flag;

    capture_contract = config.effective_frame_pipeline_policy().capture;
    capture_source_generation =
      next_capture_source_generation.fetch_add(1, std::memory_order_relaxed);

    std::call_once(windows_cpp_once_flag, []() {
      if (auto user32 = LoadLibraryA("user32.dll")) {
        if (auto f = (BOOL(*)(HANDLE)) GetProcAddress(user32, "SetProcessDpiAwarenessContext")) {
          f(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        }
        FreeLibrary(user32);
      }

      // We aren't calling MH_Uninitialize(), but that's okay because this hook lasts for the life of the process
      MH_Initialize();
      MH_CreateHookApi(L"win32u.dll", "NtGdiDdDDIGetCachedHybridQueryValue", (void *) NtGdiDdDDIGetCachedHybridQueryValueHook, nullptr);
      MH_EnableHook(MH_ALL_HOOKS);
    });

    // Get rectangle of full desktop for absolute mouse coordinates
    env_width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    env_height = GetSystemMetrics(SM_CYVIRTUALSCREEN);

    HRESULT status = CreateDXGIFactory1(IID_IDXGIFactory1, (void **) &factory);
    if (FAILED(status)) {
      BOOST_LOG(error) << "Failed to create DXGIFactory1 [0x"sv << util::hex(status).to_string_view() << ']';
      return -1;
    }

    auto adapter_name = from_utf8(config::video.adapter_name);
    const bool is_rdp_session = display_device::w_utils::is_current_session_rdp();
    auto output_name = is_rdp_session && !is_running_as_system_user ? std::wstring {} : from_utf8(display_name);
    display_device_name.clear();

    if (is_rdp_session && output_name.empty()) {
      BOOST_LOG(info) << "[Display Init] RDP session detected - using first available RDP virtual display";
    }
    else {
      BOOST_LOG(debug) << "[Display Init] Initializing display: " << display_name;
    }

    adapter_t::pointer adapter_p;
    // Tries:
    //   0 - normal pass with the configured adapter filter (if any).
    //   1 - same filter, but after nudging the display power state.
    //   2 - last resort: if the configured adapter never matched, drop the
    //       filter and accept any adapter so a misconfigured / stale
    //       adapter_name doesn't make capture init fail outright.
    for (int tries = 0; tries < 3 && !output; ++tries) {
      if (tries == 1) {
        SetThreadExecutionState(ES_DISPLAY_REQUIRED);
        Sleep(500);
      }
      if (tries == 2) {
        if (adapter_name.empty()) {
          break;
        }
        BOOST_LOG(warning) << "[Display Init] Configured adapter ["sv << to_utf8(adapter_name) << "] did not match any enumerated adapter; falling back to auto-select"sv;
        adapter_name.clear();
      }

      for (int x = 0; factory->EnumAdapters1(x, &adapter_p) != DXGI_ERROR_NOT_FOUND; ++x) {
        dxgi::adapter_t adapter_tmp { adapter_p };

        DXGI_ADAPTER_DESC1 adapter_desc;
        adapter_tmp->GetDesc1(&adapter_desc);

        if (!adapter_name.empty() && adapter_desc.Description != adapter_name) {
          continue;
        }

        dxgi::output_t::pointer output_p {};
        for (int y = 0;; ++y) {
          // Only DXGI_ERROR_NOT_FOUND ends the list; other failures leave output_p unset
          // (a Session 0 process gets DXGI_ERROR_NOT_CURRENTLY_AVAILABLE).
          const HRESULT enum_status = adapter_tmp->EnumOutputs(y, &output_p);
          if (enum_status == DXGI_ERROR_NOT_FOUND) {
            break;
          }
          if (FAILED(enum_status)) {
            BOOST_LOG(warning) << "[Display Init] Failed to enumerate outputs [0x"sv << util::hex(enum_status).to_string_view() << ']';
            break;
          }
          dxgi::output_t output_tmp { output_p };

          DXGI_OUTPUT_DESC desc;
          output_tmp->GetDesc(&desc);

          if (!output_name.empty() && desc.DeviceName != output_name) {
            continue;
          }

          const bool output_accepted = (is_rdp_session && !is_running_as_system_user) ||
                                       ((is_rdp_session || desc.AttachedToDesktop) && test_dxgi_duplication(adapter_tmp, output_tmp, false));

          if (output_accepted) {
            BOOST_LOG(is_rdp_session ? info : debug) << "[Display Init] Selected display: " << to_utf8(desc.DeviceName);

            output = std::move(output_tmp);
            display_device_name = desc.DeviceName;
            global_offset_x = desc.DesktopCoordinates.left;
            global_offset_y = desc.DesktopCoordinates.top;
            offset_x = desc.DesktopCoordinates.left;
            offset_y = desc.DesktopCoordinates.top;
            width = desc.DesktopCoordinates.right - offset_x;
            height = desc.DesktopCoordinates.bottom - offset_y;
            display_rotation = desc.Rotation;

            if (display_rotation == DXGI_MODE_ROTATION_ROTATE90 ||
                display_rotation == DXGI_MODE_ROTATION_ROTATE270) {
              width_before_rotation = height;
              height_before_rotation = width;
            }
            else {
              width_before_rotation = width;
              height_before_rotation = height;
            }

            offset_x -= GetSystemMetrics(SM_XVIRTUALSCREEN);
            offset_y -= GetSystemMetrics(SM_YVIRTUALSCREEN);

            adapter = std::move(adapter_tmp);
            break;
          }
        }

        if (output) break;
      }
    }

    if (!output) {
      BOOST_LOG(error) << "Failed to locate an output device"sv;
      return -1;
    }

    constexpr D3D_FEATURE_LEVEL featureLevels[] {
      D3D_FEATURE_LEVEL_11_1,
      D3D_FEATURE_LEVEL_11_0,
      D3D_FEATURE_LEVEL_10_1,
      D3D_FEATURE_LEVEL_10_0,
      D3D_FEATURE_LEVEL_9_3,
      D3D_FEATURE_LEVEL_9_2,
      D3D_FEATURE_LEVEL_9_1
    };

    status = adapter->QueryInterface(IID_IDXGIAdapter, (void **) &adapter_p);
    if (FAILED(status)) {
      BOOST_LOG(error) << "Failed to query IDXGIAdapter interface"sv;
      return -1;
    }

    status = D3D11CreateDevice(
      adapter_p,
      D3D_DRIVER_TYPE_UNKNOWN,
      nullptr,
      D3D11_CREATE_DEVICE_FLAGS,
      featureLevels, sizeof(featureLevels) / sizeof(D3D_FEATURE_LEVEL),
      D3D11_SDK_VERSION,
      &device,
      &feature_level,
      &device_ctx);

    adapter_p->Release();

    if (FAILED(status)) {
      BOOST_LOG(error) << "Failed to create D3D11 device [0x"sv << util::hex(status).to_string_view() << ']';
      return -1;
    }

    DXGI_ADAPTER_DESC adapter_desc;
    adapter->GetDesc(&adapter_desc);
    capture_adapter_luid =
      (static_cast<std::uint64_t>(static_cast<std::uint32_t>(adapter_desc.AdapterLuid.HighPart)) << 32) |
      static_cast<std::uint32_t>(adapter_desc.AdapterLuid.LowPart);

    BOOST_LOG(info)
      << "Device Description : " << to_utf8(adapter_desc.Description)
      << ", Vendor ID: 0x"sv << util::hex(adapter_desc.VendorId).to_string_view()
      << ", Device ID: 0x"sv << util::hex(adapter_desc.DeviceId).to_string_view()
      << ", Video Mem: "sv << adapter_desc.DedicatedVideoMemory / 1048576 << " MiB"sv
      << ", Feature Level: 0x"sv << util::hex(feature_level).to_string_view()
      << ", Capture: "sv << width << 'x' << height
      << ", Offset: "sv << offset_x << 'x' << offset_y;

    // Bump up thread priority
    {
      TOKEN_PRIVILEGES tp;
      HANDLE token;
      LUID val;

      if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
        if (LookupPrivilegeValue(NULL, SE_INC_BASE_PRIORITY_NAME, &val)) {
          tp.PrivilegeCount = 1;
          tp.Privileges[0].Luid = val;
          tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
          AdjustTokenPrivileges(token, false, &tp, sizeof(tp), NULL, NULL);
        }
        CloseHandle(token);
      }

      if (HMODULE gdi32 = GetModuleHandleA("GDI32")) {
        auto check_hags = [gdi32, this](const LUID &adapter_luid) -> bool {
          auto d3dkmt_open_adapter = (PD3DKMTOpenAdapterFromLuid) GetProcAddress(gdi32, "D3DKMTOpenAdapterFromLuid");
          auto d3dkmt_query_adapter_info = (PD3DKMTQueryAdapterInfo) GetProcAddress(gdi32, "D3DKMTQueryAdapterInfo");
          auto d3dkmt_close_adapter = (PD3DKMTCloseAdapter) GetProcAddress(gdi32, "D3DKMTCloseAdapter");
          if (!d3dkmt_open_adapter || !d3dkmt_query_adapter_info || !d3dkmt_close_adapter) {
            return false;
          }

          D3DKMT_OPENADAPTERFROMLUID d3dkmt_adapter = { adapter_luid };
          if (FAILED(d3dkmt_open_adapter(&d3dkmt_adapter))) {
            return false;
          }

          D3DKMT_WDDM_2_7_CAPS d3dkmt_adapter_caps = {};
          D3DKMT_QUERYADAPTERINFO d3dkmt_adapter_info = {};
          d3dkmt_adapter_info.hAdapter = d3dkmt_adapter.hAdapter;
          d3dkmt_adapter_info.Type = KMTQAITYPE_WDDM_2_7_CAPS;
          d3dkmt_adapter_info.pPrivateDriverData = &d3dkmt_adapter_caps;
          d3dkmt_adapter_info.PrivateDriverDataSize = sizeof(d3dkmt_adapter_caps);

          bool result = SUCCEEDED(d3dkmt_query_adapter_info(&d3dkmt_adapter_info)) && d3dkmt_adapter_caps.HwSchEnabled;

          D3DKMT_CLOSEADAPTER d3dkmt_close_adapter_wrap = { d3dkmt_adapter.hAdapter };
          d3dkmt_close_adapter(&d3dkmt_close_adapter_wrap);

          return result;
        };

        if (auto d3dkmt_set_process_priority = (PD3DKMTSetProcessSchedulingPriorityClass) GetProcAddress(gdi32, "D3DKMTSetProcessSchedulingPriorityClass")) {
          const bool hags_enabled = check_hags(adapter_desc.AdapterLuid);
          auto priority = D3DKMT_SCHEDULINGPRIORITYCLASS_REALTIME;

          // As of 2023.07, NVIDIA driver has unfixed bug(s) where "realtime" can cause unrecoverable encoding freeze or outright driver crash
          // This issue happens more frequently with HAGS, in DX12 games or when VRAM is filled close to max capacity
          // Track OBS to see if they find better workaround or NVIDIA fixes it on their end, they seem to be in communication
          if (adapter_desc.VendorId == 0x10DE && hags_enabled && !config::video.nv_realtime_hags) {
            priority = D3DKMT_SCHEDULINGPRIORITYCLASS_HIGH;
          }

          BOOST_LOG(info) << "HAGS: " << (hags_enabled ? "enabled" : "disabled")
                          << ", GPU priority: " << (priority == D3DKMT_SCHEDULINGPRIORITYCLASS_HIGH ? "high" : "realtime");

          if (FAILED(d3dkmt_set_process_priority(GetCurrentProcess(), priority))) {
            BOOST_LOG(warning) << "Failed to adjust GPU priority. Run as administrator for optimal performance.";
          }
        }
      }

      dxgi::dxgi_t dxgi;
      status = device->QueryInterface(IID_IDXGIDevice, (void **) &dxgi);
      if (FAILED(status)) {
        BOOST_LOG(warning) << "Failed to query DXGI interface [0x"sv << util::hex(status).to_string_view() << ']';
        return -1;
      }

      if (FAILED(dxgi->SetGPUThreadPriority(7))) {
        BOOST_LOG(warning) << "Failed to increase GPU thread priority.";
      }
    }

    // Try to reduce latency
    {
      dxgi::dxgi1_t dxgi {};
      if (SUCCEEDED(device->QueryInterface(IID_IDXGIDevice, (void **) &dxgi))) {
        dxgi->SetMaximumFrameLatency(1);
      }
    }

    // The capture pacing divides by this rate: 0 here was an EXCEPTION_INT_DIVIDE_BY_ZERO at the first pacing group.
    client_frame_rate = streaming::usable_client_framerate(config.framerate);

    if (config.frameRateNum > 0 && config.frameRateDen > 0) {
      client_frame_rate_rational = { static_cast<UINT>(config.frameRateNum), static_cast<UINT>(config.frameRateDen) };
      BOOST_LOG(info) << "Fractional framerate: " << config.frameRateNum << "/" << config.frameRateDen
                      << " (" << static_cast<double>(config.frameRateNum) / config.frameRateDen << " fps)";
    }
    else {
      client_frame_rate_rational = { static_cast<UINT>(client_frame_rate), 1 };
    }

    dxgi::output6_t output6 {};
    status = output->QueryInterface(IID_IDXGIOutput6, (void **) &output6);
    if (SUCCEEDED(status)) {
      DXGI_OUTPUT_DESC1 desc1;
      output6->GetDesc1(&desc1);

      auto is_hdr_metadata_valid = [](const DXGI_OUTPUT_DESC1 &desc) {
        return desc.MinLuminance >= 0 &&
               desc.MinLuminance < desc.MaxLuminance &&
               desc.MaxLuminance > 0 &&
               desc.MaxFullFrameLuminance <= desc.MaxLuminance &&
               desc.MaxFullFrameLuminance <= 4000;
      };

      if (!is_hdr_metadata_valid(desc1) && !is_rdp_session) {
        for (int retry = 0; retry < 3 && !is_hdr_metadata_valid(desc1); ++retry) {
          std::this_thread::sleep_for(std::chrono::milliseconds(100 * (1 << retry)));
          output6->GetDesc1(&desc1);
        }
      }

      BOOST_LOG(info)
        << "HDR: "sv << colorspace_to_string(desc1.ColorSpace)
        << ", Bits: "sv << desc1.BitsPerColor
        << ", Luminance: "sv << desc1.MinLuminance << '/' << desc1.MaxLuminance << '/' << desc1.MaxFullFrameLuminance << " nits"sv;

      // The output descriptor describes display signaling, not the captured
      // framebuffer. SDR ACM still reports G22 while DWM composes linear FP16.
      const auto advanced_color = query_advanced_color_enabled(display_device_name);
      capture_linear_gamma = capture_gamma_is_linear(desc1.ColorSpace, advanced_color.value_or(false));
      BOOST_LOG(info) << "Windows Advanced Color: "sv
                      << (advanced_color ? (*advanced_color ? "enabled" : "disabled") : "unavailable");
      BOOST_LOG(info) << "Capture gamma: "sv
                      << (capture_linear_gamma ? "linear scRGB (FP16 input)" : "sRGB (G22)");
    }

    if (!timer || !*timer) {
      BOOST_LOG(error) << "Uninitialized high precision timer";
      return -1;
    }

    // Initialize HDR metadata cache for change detection
    hlg_baseline.reset();
    cached_hdr_metadata.reset();
    last_hdr_check_time = std::chrono::steady_clock::now();

    return 0;
  }

  captured_frame_desc_t
  display_base_t::describe_captured_frame(DXGI_FORMAT format, bool borrowed) const {
    return describe_dxgi_captured_frame(
      format,
      capture_linear_gamma,
      borrowed,
      capture_adapter_luid,
      capture_source_generation);
  }

  std::string
  display_base_t::captured_display_name() const {
    return captures_monitor ? to_utf8(display_device_name) : std::string {};
  }

  display_base_t::~display_base_t() {
    if (capture_registered) {
      note_capture_ended(display_device_name);
    }
  }

  void
  display_base_t::register_captured_output() {
    if (capture_registered) {
      return;
    }
    note_capture_started(display_device_name);
    capture_registered = true;
  }

  bool
  display_base_t::is_hdr() {
    dxgi::output6_t output6 {};

    auto status = output->QueryInterface(IID_IDXGIOutput6, (void **) &output6);
    if (FAILED(status)) {
      BOOST_LOG(warning) << "Failed to query IDXGIOutput6 from the output"sv;
      return false;
    }

    DXGI_OUTPUT_DESC1 desc1;
    output6->GetDesc1(&desc1);

    return desc1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
  }

  std::optional<float>
  display_base_t::sdr_white_nits() const {
    if (display_device_name.empty()) {
      return std::nullopt;
    }

    UINT32 path_count = 0;
    UINT32 mode_count = 0;
    LONG status = GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count);
    if (status != ERROR_SUCCESS) {
      return std::nullopt;
    }

    // Display topology can change between sizing and querying. Retry once with
    // refreshed sizes if QueryDisplayConfig reports an insufficient buffer.
    for (int attempt = 0; attempt < 2; ++attempt) {
      std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
      std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
      UINT32 queried_path_count = path_count;
      UINT32 queried_mode_count = mode_count;
      status = QueryDisplayConfig(
        QDC_ONLY_ACTIVE_PATHS,
        &queried_path_count,
        paths.data(),
        &queried_mode_count,
        modes.data(),
        nullptr);
      if (status == ERROR_INSUFFICIENT_BUFFER) {
        status = GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count);
        if (status == ERROR_SUCCESS) {
          continue;
        }
      }
      if (status != ERROR_SUCCESS) {
        return std::nullopt;
      }

      paths.resize(queried_path_count);
      for (const auto &path : paths) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source_name {};
        source_name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        source_name.header.size = sizeof(source_name);
        source_name.header.adapterId = path.sourceInfo.adapterId;
        source_name.header.id = path.sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&source_name.header) != ERROR_SUCCESS ||
            _wcsicmp(display_device_name.c_str(), source_name.viewGdiDeviceName) != 0) {
          continue;
        }

        DISPLAYCONFIG_SDR_WHITE_LEVEL white_level {};
        white_level.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
        white_level.header.size = sizeof(white_level);
        white_level.header.adapterId = path.targetInfo.adapterId;
        white_level.header.id = path.targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&white_level.header) != ERROR_SUCCESS) {
          return std::nullopt;
        }

        // DISPLAYCONFIG_SDR_WHITE_LEVEL is an x1000 multiplier of the nominal
        // 80-nit scRGB reference white.
        const float nits = static_cast<float>(white_level.SDRWhiteLevel) * 80.0f / 1000.0f;
        if (std::isfinite(nits) && nits >= 1.0f && nits <= 10000.0f) {
          return nits;
        }
        return std::nullopt;
      }

      return std::nullopt;
    }

    return std::nullopt;
  }

  bool
  display_base_t::get_hdr_metadata(SS_HDR_METADATA &metadata) {
    dxgi::output6_t output6 {};

    std::memset(&metadata, 0, sizeof(metadata));

    auto status = output->QueryInterface(IID_IDXGIOutput6, (void **) &output6);
    if (FAILED(status)) {
      BOOST_LOG(warning) << "Failed to query IDXGIOutput6 from the output"sv;
      return false;
    }

    DXGI_OUTPUT_DESC1 desc1;
    output6->GetDesc1(&desc1);

    // The primaries reported here seem to correspond to scRGB (Rec. 709)
    // which we then convert to Rec 2020 in our scRGB FP16 -> PQ shader
    // prior to encoding. It's not clear to me if we're supposed to report
    // the primaries of the original colorspace or the one we've converted
    // it to, but let's just report Rec 2020 primaries and D65 white level
    // to avoid confusing clients by reporting Rec 709 primaries with a
    // Rec 2020 colorspace. It seems like most clients ignore the primaries
    // in the metadata anyway (luminance range is most important).
    desc1.RedPrimary[0] = 0.708f;
    desc1.RedPrimary[1] = 0.292f;
    desc1.GreenPrimary[0] = 0.170f;
    desc1.GreenPrimary[1] = 0.797f;
    desc1.BluePrimary[0] = 0.131f;
    desc1.BluePrimary[1] = 0.046f;
    desc1.WhitePoint[0] = 0.3127f;
    desc1.WhitePoint[1] = 0.3290f;

    metadata.displayPrimaries[0].x = desc1.RedPrimary[0] * 50000;
    metadata.displayPrimaries[0].y = desc1.RedPrimary[1] * 50000;
    metadata.displayPrimaries[1].x = desc1.GreenPrimary[0] * 50000;
    metadata.displayPrimaries[1].y = desc1.GreenPrimary[1] * 50000;
    metadata.displayPrimaries[2].x = desc1.BluePrimary[0] * 50000;
    metadata.displayPrimaries[2].y = desc1.BluePrimary[1] * 50000;

    metadata.whitePoint.x = desc1.WhitePoint[0] * 50000;
    metadata.whitePoint.y = desc1.WhitePoint[1] * 50000;

    metadata.maxDisplayLuminance = desc1.MaxLuminance;
    metadata.minDisplayLuminance = desc1.MinLuminance * 10000;

    // These are content-specific metadata parameters that this interface doesn't give us
    metadata.maxContentLightLevel = 0;
    metadata.maxFrameAverageLightLevel = 0;

    metadata.maxFullFrameLuminance = desc1.MaxFullFrameLuminance;

    return true;
  }

  const char *format_str[] = {
    "DXGI_FORMAT_UNKNOWN",
    "DXGI_FORMAT_R32G32B32A32_TYPELESS",
    "DXGI_FORMAT_R32G32B32A32_FLOAT",
    "DXGI_FORMAT_R32G32B32A32_UINT",
    "DXGI_FORMAT_R32G32B32A32_SINT",
    "DXGI_FORMAT_R32G32B32_TYPELESS",
    "DXGI_FORMAT_R32G32B32_FLOAT",
    "DXGI_FORMAT_R32G32B32_UINT",
    "DXGI_FORMAT_R32G32B32_SINT",
    "DXGI_FORMAT_R16G16B16A16_TYPELESS",
    "DXGI_FORMAT_R16G16B16A16_FLOAT",
    "DXGI_FORMAT_R16G16B16A16_UNORM",
    "DXGI_FORMAT_R16G16B16A16_UINT",
    "DXGI_FORMAT_R16G16B16A16_SNORM",
    "DXGI_FORMAT_R16G16B16A16_SINT",
    "DXGI_FORMAT_R32G32_TYPELESS",
    "DXGI_FORMAT_R32G32_FLOAT",
    "DXGI_FORMAT_R32G32_UINT",
    "DXGI_FORMAT_R32G32_SINT",
    "DXGI_FORMAT_R32G8X24_TYPELESS",
    "DXGI_FORMAT_D32_FLOAT_S8X24_UINT",
    "DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS",
    "DXGI_FORMAT_X32_TYPELESS_G8X24_UINT",
    "DXGI_FORMAT_R10G10B10A2_TYPELESS",
    "DXGI_FORMAT_R10G10B10A2_UNORM",
    "DXGI_FORMAT_R10G10B10A2_UINT",
    "DXGI_FORMAT_R11G11B10_FLOAT",
    "DXGI_FORMAT_R8G8B8A8_TYPELESS",
    "DXGI_FORMAT_R8G8B8A8_UNORM",
    "DXGI_FORMAT_R8G8B8A8_UNORM_SRGB",
    "DXGI_FORMAT_R8G8B8A8_UINT",
    "DXGI_FORMAT_R8G8B8A8_SNORM",
    "DXGI_FORMAT_R8G8B8A8_SINT",
    "DXGI_FORMAT_R16G16_TYPELESS",
    "DXGI_FORMAT_R16G16_FLOAT",
    "DXGI_FORMAT_R16G16_UNORM",
    "DXGI_FORMAT_R16G16_UINT",
    "DXGI_FORMAT_R16G16_SNORM",
    "DXGI_FORMAT_R16G16_SINT",
    "DXGI_FORMAT_R32_TYPELESS",
    "DXGI_FORMAT_D32_FLOAT",
    "DXGI_FORMAT_R32_FLOAT",
    "DXGI_FORMAT_R32_UINT",
    "DXGI_FORMAT_R32_SINT",
    "DXGI_FORMAT_R24G8_TYPELESS",
    "DXGI_FORMAT_D24_UNORM_S8_UINT",
    "DXGI_FORMAT_R24_UNORM_X8_TYPELESS",
    "DXGI_FORMAT_X24_TYPELESS_G8_UINT",
    "DXGI_FORMAT_R8G8_TYPELESS",
    "DXGI_FORMAT_R8G8_UNORM",
    "DXGI_FORMAT_R8G8_UINT",
    "DXGI_FORMAT_R8G8_SNORM",
    "DXGI_FORMAT_R8G8_SINT",
    "DXGI_FORMAT_R16_TYPELESS",
    "DXGI_FORMAT_R16_FLOAT",
    "DXGI_FORMAT_D16_UNORM",
    "DXGI_FORMAT_R16_UNORM",
    "DXGI_FORMAT_R16_UINT",
    "DXGI_FORMAT_R16_SNORM",
    "DXGI_FORMAT_R16_SINT",
    "DXGI_FORMAT_R8_TYPELESS",
    "DXGI_FORMAT_R8_UNORM",
    "DXGI_FORMAT_R8_UINT",
    "DXGI_FORMAT_R8_SNORM",
    "DXGI_FORMAT_R8_SINT",
    "DXGI_FORMAT_A8_UNORM",
    "DXGI_FORMAT_R1_UNORM",
    "DXGI_FORMAT_R9G9B9E5_SHAREDEXP",
    "DXGI_FORMAT_R8G8_B8G8_UNORM",
    "DXGI_FORMAT_G8R8_G8B8_UNORM",
    "DXGI_FORMAT_BC1_TYPELESS",
    "DXGI_FORMAT_BC1_UNORM",
    "DXGI_FORMAT_BC1_UNORM_SRGB",
    "DXGI_FORMAT_BC2_TYPELESS",
    "DXGI_FORMAT_BC2_UNORM",
    "DXGI_FORMAT_BC2_UNORM_SRGB",
    "DXGI_FORMAT_BC3_TYPELESS",
    "DXGI_FORMAT_BC3_UNORM",
    "DXGI_FORMAT_BC3_UNORM_SRGB",
    "DXGI_FORMAT_BC4_TYPELESS",
    "DXGI_FORMAT_BC4_UNORM",
    "DXGI_FORMAT_BC4_SNORM",
    "DXGI_FORMAT_BC5_TYPELESS",
    "DXGI_FORMAT_BC5_UNORM",
    "DXGI_FORMAT_BC5_SNORM",
    "DXGI_FORMAT_B5G6R5_UNORM",
    "DXGI_FORMAT_B5G5R5A1_UNORM",
    "DXGI_FORMAT_B8G8R8A8_UNORM",
    "DXGI_FORMAT_B8G8R8X8_UNORM",
    "DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM",
    "DXGI_FORMAT_B8G8R8A8_TYPELESS",
    "DXGI_FORMAT_B8G8R8A8_UNORM_SRGB",
    "DXGI_FORMAT_B8G8R8X8_TYPELESS",
    "DXGI_FORMAT_B8G8R8X8_UNORM_SRGB",
    "DXGI_FORMAT_BC6H_TYPELESS",
    "DXGI_FORMAT_BC6H_UF16",
    "DXGI_FORMAT_BC6H_SF16",
    "DXGI_FORMAT_BC7_TYPELESS",
    "DXGI_FORMAT_BC7_UNORM",
    "DXGI_FORMAT_BC7_UNORM_SRGB",
    "DXGI_FORMAT_AYUV",
    "DXGI_FORMAT_Y410",
    "DXGI_FORMAT_Y416",
    "DXGI_FORMAT_NV12",
    "DXGI_FORMAT_P010",
    "DXGI_FORMAT_P016",
    "DXGI_FORMAT_420_OPAQUE",
    "DXGI_FORMAT_YUY2",
    "DXGI_FORMAT_Y210",
    "DXGI_FORMAT_Y216",
    "DXGI_FORMAT_NV11",
    "DXGI_FORMAT_AI44",
    "DXGI_FORMAT_IA44",
    "DXGI_FORMAT_P8",
    "DXGI_FORMAT_A8P8",
    "DXGI_FORMAT_B4G4R4A4_UNORM",

    NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,

    "DXGI_FORMAT_P208",
    "DXGI_FORMAT_V208",
    "DXGI_FORMAT_V408"
  };

  const char *
  display_base_t::dxgi_format_to_string(DXGI_FORMAT format) {
    // The table is indexed directly by the DXGI_FORMAT value, but it only covers the
    // contiguous range of documented formats and contains NULL holes for the reserved
    // values between B4G4R4A4_UNORM (115) and P208 (130). Formats outside that range
    // (e.g. A4B4G4R4_UNORM = 191, the sampler feedback opaque formats, or a bogus value
    // from a driver) would otherwise read out of bounds, and the NULL holes would be
    // streamed as a null char pointer, which is undefined behavior.
    if (format >= std::size(format_str) || !format_str[format]) {
      return "DXGI_FORMAT_UNRECOGNIZED";
    }
    return format_str[format];
  }

  const char *
  display_base_t::colorspace_to_string(DXGI_COLOR_SPACE_TYPE type) {
    const char *type_str[] = {
      "DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709",
      "DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709",
      "DXGI_COLOR_SPACE_RGB_STUDIO_G22_NONE_P709",
      "DXGI_COLOR_SPACE_RGB_STUDIO_G22_NONE_P2020",
      "DXGI_COLOR_SPACE_RESERVED",
      "DXGI_COLOR_SPACE_YCBCR_FULL_G22_NONE_P709_X601",
      "DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601",
      "DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601",
      "DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709",
      "DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709",
      "DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P2020",
      "DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P2020",
      "DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020",
      "DXGI_COLOR_SPACE_YCBCR_STUDIO_G2084_LEFT_P2020",
      "DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020",
      "DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_TOPLEFT_P2020",
      "DXGI_COLOR_SPACE_YCBCR_STUDIO_G2084_TOPLEFT_P2020",
      "DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P2020",
      "DXGI_COLOR_SPACE_YCBCR_STUDIO_GHLG_TOPLEFT_P2020",
      "DXGI_COLOR_SPACE_YCBCR_FULL_GHLG_TOPLEFT_P2020",
      "DXGI_COLOR_SPACE_RGB_STUDIO_G24_NONE_P709",
      "DXGI_COLOR_SPACE_RGB_STUDIO_G24_NONE_P2020",
      "DXGI_COLOR_SPACE_YCBCR_STUDIO_G24_LEFT_P709",
      "DXGI_COLOR_SPACE_YCBCR_STUDIO_G24_LEFT_P2020",
      "DXGI_COLOR_SPACE_YCBCR_STUDIO_G24_TOPLEFT_P2020",
    };

    if (type < ARRAYSIZE(type_str)) {
      return type_str[type];
    }
    else {
      return "UNKNOWN";
    }
  }

}  // namespace platf::dxgi

namespace platf {
  /**
   * Pick a display adapter and capture method.
   * @param hwdevice_type enables possible use of hardware encoder
   */
  std::shared_ptr<display_t>
  display(mem_type_e hwdevice_type, const std::string &display_name, const video::config_t &config) {
    // Recover ConsentPromptBehaviorAdmin if Sunshine previously crashed during WGC capture (runs only once)
    dxgi::recover_secure_desktop();

    // Every capture method below produces DXGI textures or system memory. An encoder that asks for another kind of memory (the Vulkan encoder, tried during
    // the encoder probe) has no capture method here, which is an ordinary answer of the probe and not a failure of the display.
    if (hwdevice_type != mem_type_e::dxgi && hwdevice_type != mem_type_e::system) {
      BOOST_LOG(debug) << "No capture method produces this memory type on Windows, skipping display creation"sv;
      return nullptr;
    }

    auto try_init = [&](auto disp) -> std::shared_ptr<display_t> {
      if (!disp->init(config, display_name)) {
        // The backend's own init has succeeded, so the output is being captured from now on (a capture that
        // ends later is destroyed, and the destructor takes the registration back). A window capture keeps no
        // monitor and is not registered.
        if (disp->captures_monitor) {
          disp->register_captured_output();
        }
        return disp;
      }
      return nullptr;
    };

    // Build list of capture methods to try.
    std::vector<std::string> try_types;
    const auto capture_backend = config.capture_backend_override.empty() ? config::video.capture : config.capture_backend_override;

    // Only try direct capture for the actual, unambiguous virtual output.
    // Automatic encoder/diagnostic probes keep the existing DDX/WGC order.
    const bool direct_target =
      (capture_backend == "vdd" || (capture_backend.empty() && config.allow_vdd_autoselect)) &&
      hwdevice_type == mem_type_e::dxgi && config::video.capture_target != "window" &&
      (is_running_as_system_user || !display_device::w_utils::is_current_session_rdp()) &&
      dxgi::vdd_capture_policy::is_direct_target(display_device::enum_available_devices(), display_name, ZAKO_NAME);

    if (capture_backend.empty()) {
      if (is_running_as_system_user) {
        try_types = { "ddx" };
        if (!direct_target) {
          BOOST_LOG(info) << "Running in service mode, using DDX capture (WGC not available in services)"sv;
        }
      }
      else {
        try_types = { "ddx", "wgc" };
      }
    }
    else if (capture_backend == "wgc" && is_running_as_system_user) {
      BOOST_LOG(warning) << "WGC capture is not available in service mode. Automatically switching to DDX capture."sv;
      try_types = { "ddx" };
    }
    else if (capture_backend == "vdd") {
      try_types = { "ddx" };
      if (!direct_target) {
        BOOST_LOG(info) << "Zako Direct is not applicable to the selected capture target; using DDX"sv;
      }
    }
    else {
      try_types = { capture_backend };
    }

    if (direct_target) {
      try_types.insert(try_types.begin(), "vdd");
    }

    for (const auto &type : try_types) {
      std::shared_ptr<display_t> ret;

      if (type == "amd" && hwdevice_type == mem_type_e::dxgi) {
        ret = try_init(std::make_shared<dxgi::display_amd_vram_t>());
      }
      else if (type == "vdd" && hwdevice_type == mem_type_e::dxgi) {
        // ZakoVDD direct shared-texture capture. Works in SYSTEM context and
        // before user logon. Only valid when the selected display is a VDD
        // virtual monitor.
        ret = try_init(std::make_shared<dxgi::display_vdd_vram_t>());
      }
      else if (type == "ddx") {
        if (hwdevice_type == mem_type_e::dxgi) {
          ret = try_init(std::make_shared<dxgi::display_ddup_vram_t>());
        }
        else if (hwdevice_type == mem_type_e::system) {
          ret = try_init(std::make_shared<dxgi::display_ddup_ram_t>());
        }
      }
      else if (type == "wgc" && !is_running_as_system_user) {
        if (hwdevice_type == mem_type_e::dxgi) {
          ret = try_init(std::make_shared<dxgi::display_wgc_vram_t>());
        }
        else if (hwdevice_type == mem_type_e::system) {
          ret = try_init(std::make_shared<dxgi::display_wgc_ram_t>());
        }
      }

      if (ret) {
        cursor_channel::set_producer_available(type == "ddx" || type == "vdd");
        return ret;
      }

      if (type == "vdd") {
        BOOST_LOG(warning) << "[vdd] direct capture initialization failed; trying DDX capture for the selected VDD output"sv;
      }
    }

    BOOST_LOG(error) << "Failed to create display for: " << display_name;
    cursor_channel::set_producer_available(false);
    return nullptr;
  }

  std::vector<std::string>
  display_names(mem_type_e) {
    std::vector<std::string> display_names;

    HRESULT status;

    BOOST_LOG(debug) << "Detecting monitors..."sv;

    // We sync the thread desktop once before we start the enumeration process
    // to ensure test_dxgi_duplication() returns consistent results for all GPUs
    // even if the current desktop changes during our enumeration process.
    // It is critical that we either fully succeed in enumeration or fully fail,
    // otherwise it can lead to the capture code switching monitors unexpectedly.
    syncThreadDesktop();

    dxgi::factory1_t factory;
    status = CreateDXGIFactory1(IID_IDXGIFactory1, (void **) &factory);
    if (FAILED(status)) {
      BOOST_LOG(error) << "Failed to create DXGIFactory1 [0x"sv << util::hex(status).to_string_view() << ']';
      return {};
    }

    dxgi::adapter_t::pointer adapter_p;
    for (int x = 0; factory->EnumAdapters1(x, &adapter_p) != DXGI_ERROR_NOT_FOUND; ++x) {
      dxgi::adapter_t adapter { adapter_p };
      DXGI_ADAPTER_DESC1 adapter_desc;
      adapter->GetDesc1(&adapter_desc);

      BOOST_LOG(debug)
        << std::endl
        << "ADAPTER:"sv
        << ",Device Name: "sv << to_utf8(adapter_desc.Description)
        << ",Device Vendor ID : 0x"sv << util::hex(adapter_desc.VendorId).to_string_view()
        << ",Device Device ID : 0x"sv << util::hex(adapter_desc.DeviceId).to_string_view()
        << ",Device Video Mem : "sv << adapter_desc.DedicatedVideoMemory / 1048576 << " MiB"sv
        << ",Device Sys Mem: "sv << adapter_desc.DedicatedSystemMemory / 1048576 << " MiB"sv
        << ",Share Sys Mem: "sv << adapter_desc.SharedSystemMemory / 1048576 << " MiB"sv;

      dxgi::output_t::pointer output_p {};
      for (int y = 0;; ++y) {
        const HRESULT enum_status = adapter->EnumOutputs(y, &output_p);
        if (enum_status == DXGI_ERROR_NOT_FOUND) {
          break;
        }
        if (FAILED(enum_status)) {
          BOOST_LOG(warning) << "Failed to enumerate outputs [0x"sv << util::hex(enum_status).to_string_view() << ']';
          break;
        }
        dxgi::output_t output { output_p };

        DXGI_OUTPUT_DESC desc;
        output->GetDesc(&desc);

        auto device_name = to_utf8(desc.DeviceName);

        auto width = desc.DesktopCoordinates.right - desc.DesktopCoordinates.left;
        auto height = desc.DesktopCoordinates.bottom - desc.DesktopCoordinates.top;

        BOOST_LOG(debug)
          << "Output Name: "sv << device_name
          << ",AttachedToDesktop : "sv << (desc.AttachedToDesktop ? "yes"sv : "no"sv)
          << ",Resolution: "sv << width << 'x' << height;

        // Don't include the display in the list if we can't actually capture it
        // In RDP sessions, accept any enumerated output since virtual displays may not report attachment status correctly
        bool is_rdp = display_device::w_utils::is_current_session_rdp();

        bool can_capture = false;

        if (is_rdp && !is_running_as_system_user) {
          // In RDP, accept any enumerated output regardless of AttachedToDesktop status
          // Virtual displays may not report this correctly
          can_capture = true;
          BOOST_LOG(debug) << "[Display] RDP session: accepting enumerated display (AttachedToDesktop="
                           << (desc.AttachedToDesktop ? "yes" : "no") << "): " << device_name;
        }
        else if (is_rdp || desc.AttachedToDesktop) {
          // Test capture for desktop-attached outputs and SYSTEM RDP outputs.
          can_capture = dxgi::test_dxgi_duplication(adapter, output, true);
          if (can_capture) {
            BOOST_LOG(debug) << "[Display] Desktop Duplication test passed: " << device_name;
          }
          else if (dxgi::is_captured_display_device_name(desc.DeviceName)) {
            // An output that is being captured right now is capturable by definition. A second
            // DuplicateOutput() on an output the capture already duplicates can fail (seen as
            // E_INVALIDARG), and dropping the only active display leaves clients without a
            // display target for scale control (#1493).
            can_capture = true;
            BOOST_LOG(debug) << "[Display] Keeping captured display despite failed DXGI test: " << device_name;
          }
          else {
            BOOST_LOG(debug) << "[Display] 跳过 DXGI测试失败 不可用显示器: " << device_name;
          }
        }
        else {
          BOOST_LOG(debug) << "[Display] 跳过 None AttachedToDesktop 不可用显示器: " << device_name;
        }

        if (can_capture) {
          display_names.emplace_back(std::move(device_name));
          BOOST_LOG(debug) << "[Display] 添加可用显示器: " << device_name;
        }
      }
    }
    BOOST_LOG(debug) << "[Display] 显示器枚举完成，找到 " << display_names.size() << " 个可用显示器";
    return display_names;
  }

  std::vector<std::string>
  adapter_names() {
    std::vector<std::string> adapter_names;

    HRESULT status;

    dxgi::factory1_t factory;
    status = CreateDXGIFactory1(IID_IDXGIFactory1, (void **) &factory);
    if (FAILED(status)) {
      BOOST_LOG(error) << "Failed to create DXGIFactory1 [0x"sv << util::hex(status).to_string_view() << ']';
      return {};
    }

    dxgi::adapter_t::pointer adapter_p;
    for (int x = 0; factory->EnumAdapters1(x, &adapter_p) != DXGI_ERROR_NOT_FOUND; ++x) {
      dxgi::adapter_t adapter { adapter_p };
      DXGI_ADAPTER_DESC1 adapter_desc;
      adapter->GetDesc1(&adapter_desc);

      auto adapter_name = to_utf8(adapter_desc.Description);
      adapter_names.emplace_back(std::move(adapter_name));
    }

    return adapter_names;
  }

  std::string
  gpu_signature() {
    dxgi::factory1_t factory;
    if (FAILED(CreateDXGIFactory1(IID_IDXGIFactory1, (void **) &factory))) {
      return {};
    }

    std::string signature;
    dxgi::adapter_t::pointer adapter_p;
    for (int x = 0; factory->EnumAdapters1(x, &adapter_p) != DXGI_ERROR_NOT_FOUND; ++x) {
      dxgi::adapter_t adapter { adapter_p };
      DXGI_ADAPTER_DESC1 desc;
      if (FAILED(adapter->GetDesc1(&desc))) {
        return {};
      }
      // The user-mode driver version changes with every driver install; without it a new driver on the same card would reuse the old answer.
      LARGE_INTEGER driver_version {};
      if (FAILED(adapter->CheckInterfaceSupport(IID_IDXGIDevice, &driver_version))) {
        driver_version.QuadPart = 0;
      }
      char piece[160];
      std::snprintf(piece, sizeof(piece), "%04x:%04x:%08lx%08lx:%016llx:%08x;", desc.VendorId, desc.DeviceId,
        static_cast<unsigned long>(desc.AdapterLuid.HighPart), static_cast<unsigned long>(desc.AdapterLuid.LowPart),
        static_cast<unsigned long long>(driver_version.QuadPart), desc.Flags);
      signature += piece;
    }
    return signature;
  }

  /**
   * @brief Returns if GPUs/drivers have changed since the last call to this function.
   * @return `true` if a change has occurred or if it is unknown whether a change occurred.
   */
  bool
  needs_encoder_reenumeration() {
    // Serialize access to the static DXGI factory
    static std::mutex reenumeration_state_lock;
    auto lg = std::lock_guard(reenumeration_state_lock);

    // Keep a reference to the DXGI factory, which will keep track of changes internally.
    static dxgi::factory1_t factory;
    if (!factory || !factory->IsCurrent()) {
      factory.reset();

      auto status = CreateDXGIFactory1(IID_IDXGIFactory1, (void **) &factory);
      if (FAILED(status)) {
        BOOST_LOG(error) << "Failed to create DXGIFactory1 [0x"sv << util::hex(status).to_string_view() << ']';
        factory.release();
      }

      // Always request reenumeration on the first streaming session just to ensure we
      // can deal with any initialization races that may occur when the system is booting.
      BOOST_LOG(info) << "Encoder reenumeration is required"sv;
      return true;
    }
    else {
      // The DXGI factory from last time is still current, so no encoder changes have occurred.
      return false;
    }
  }
}  // namespace platf
