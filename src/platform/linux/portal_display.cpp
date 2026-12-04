/**
 * @file src/platform/linux/portal_display.cpp
 * @brief Wayland capture through the ScreenCast portal plus PipeWire.
 */
#include "src/platform/linux/portal_display.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <thread>
#include <utility>
#include <vector>

#include <unistd.h>

#include <boost/log/trivial.hpp>

#include "src/config.h"
#include "src/video.h"
#include "src/platform/linux/frame_pacing.h"
#include "src/platform/linux/portal_capture.h"
#include "src/platform/linux/portal_screencast.h"
#include "src/platform/linux/portal_token.h"
#include "../../nvenc/linux/nvenc_device.h"

using namespace std::literals;

namespace platf {

#if defined(SUNSHINE_HAVE_SDBUS) && defined(SUNSHINE_HAVE_PIPEWIRE)

  namespace {
    using namespace std::chrono_literals;

    class portal_img_t: public platf::img_t {
    public:
      std::vector<std::uint8_t> pixels;
    };

    class portal_display_t: public platf::display_t {
    public:
      int
      init(platf::mem_type_e hwdevice_type, const ::video::config_t &config) {
        if (hwdevice_type != platf::mem_type_e::system) {
          BOOST_LOG(error) << "Portal capture hands out system-memory frames only"sv;
          return -1;
        }

        delay = std::chrono::nanoseconds { 1s } / config.framerate;

        std::string reason;
        screencast = linux_portal::screencast_t::open(&reason);
        if (!screencast) {
          BOOST_LOG(error) << "Could not reach the ScreenCast portal: "sv << reason;
          return -1;
        }

        auto caps = screencast->capabilities(&reason);
        if (!caps) {
          BOOST_LOG(error) << "Could not query the ScreenCast capabilities: "sv << reason;
          return -1;
        }
        if (caps->version < 4) {
          BOOST_LOG(error) << "The ScreenCast portal is too old for OpenPipeWireRemote (version "sv << caps->version << ')';
          return -1;
        }

        // Window capture asks the portal for a window source; anything else asks for a monitor.
        // The user makes the actual pick in the dialog the portal shows during Start.
        const auto window_capture = config::video.capture_target == "window";
        const std::uint32_t wanted = window_capture ? linux_portal::source::window : linux_portal::source::monitor;
        if ((caps->source_types & wanted) == 0) {
          BOOST_LOG(error) << "The ScreenCast portal cannot stream "sv
                           << (window_capture ? "windows"sv : "monitors"sv) << " (available types: "sv << caps->source_types << ')';
          return -1;
        }

        if (!screencast->create_session(&reason)) {
          BOOST_LOG(error) << "Could not create a ScreenCast session: "sv << reason;
          return -1;
        }

        // A token from the previous session lets the portal restore the same source without a
        // picker. persist_mode 2 = "persist for the lifetime of the session", which is what a
        // restore token needs; the portal answers with a fresh token that replaces ours.
        const std::string source_key = window_capture ? "window" : "monitor";
        const auto restore_token = linux_portal::read_restore_token(source_key);

        std::string used_token;
        auto started = screencast->start_session(wanted, linux_portal::cursor::embedded, false,
          restore_token, 2, &used_token, &reason);
        if (!started) {
          BOOST_LOG(error) << "The portal did not start the stream: "sv << reason;
          return -1;
        }
        if (!restore_token.empty() && used_token.empty()) {
          // The portal no longer accepts the stored token, so drop it and say so once: the picker
          // the user just saw was the price of that stale file.
          linux_portal::clear_restore_token(source_key);
          BOOST_LOG(warning) << "The stored portal restore token was refused; cleared it and asked again without it"sv;
        }
        if (started->streams.empty()) {
          BOOST_LOG(error) << "The portal started a session without any stream"sv;
          return -1;
        }

        if (!started->restore_token.empty() && started->restore_token != restore_token) {
          if (linux_portal::save_restore_token(source_key, started->restore_token)) {
            BOOST_LOG(info) << "Stored a new portal restore token"sv;
          }
        }

        const auto &stream = started->streams.front();

        const auto remote_fd = screencast->open_pipewire_remote(&reason);
        if (remote_fd < 0) {
          BOOST_LOG(error) << "Could not open the PipeWire remote: "sv << reason;
          return -1;
        }

        width = stream.width;
        height = stream.height;
        env_width = width;
        env_height = height;

        consumer = linux_portal::capture_t::open(stream.pipewire_node, remote_fd, width, height, &reason);
        ::close(remote_fd);
        if (!consumer) {
          BOOST_LOG(error) << "Could not consume the portal's video stream: "sv << reason;
          return -1;
        }

        BOOST_LOG(info) << "Streaming the portal "sv << (window_capture ? "window"sv : "monitor"sv)
                        << " at "sv << width << 'x' << height;
        return 0;
      }

      platf::capture_e
      capture(const push_captured_image_cb_t &push_captured_image_cb, const pull_free_image_cb_t &pull_free_image_cb, bool *cursor) override {
        // The portal already composited the cursor into the stream when the source asked for it;
        // nothing to switch per frame.
        (void) cursor;

        frame_pacing::pacer_t pacer { delay };
        sleep_overshoot_logger.reset();

        while (true) {
          // The portal can end the session under us (window closed, source revoked, portal exit);
          // a dead PipeWire node would otherwise just stop producing frames forever.
          if (screencast && screencast->session_closed()) {
            BOOST_LOG(warning) << "The portal closed the ScreenCast session; ending the stream"sv;
            return platf::capture_e::error;
          }

          auto now = std::chrono::steady_clock::now();
          if (const auto target = pacer.wait_target(now)) {
            std::this_thread::sleep_for(*target - now);
            sleep_overshoot_logger.first_point(*target);
            sleep_overshoot_logger.second_point_now_and_log();
          }

          std::string reason;
          auto frame = consumer->next_frame(1000ms, &reason);
          if (!frame) {
            if (!reason.empty()) {
              BOOST_LOG(error) << "Portal frame consumer failed: "sv << reason;
              return platf::capture_e::error;
            }

            // No frame this slot; keep the cadence and tell the pipeline the slot was empty.
            pacer.reset();
            { std::shared_ptr<platf::img_t> nothing; push_captured_image_cb(std::move(nothing), false); }
            continue;
          }

          std::shared_ptr<platf::img_t> img_out;
          if (!pull_free_image_cb(img_out)) {
            return platf::capture_e::interrupted;
          }
          if (!img_out) {
            return platf::capture_e::interrupted;
          }

          auto img = std::static_pointer_cast<portal_img_t>(img_out);
          linux_portal::copy_frame_rows(img->pixels.data(), img->row_pitch, img->height, *frame);

          img->frame_timestamp = std::chrono::steady_clock::time_point { std::chrono::nanoseconds { static_cast<std::int64_t>(frame->timestamp_ns) } };
          pacer.observe(img->frame_timestamp);

          if (!push_captured_image_cb(std::move(img_out), true)) {
            return platf::capture_e::ok;
          }
        }

        return platf::capture_e::ok;
      }

      std::shared_ptr<platf::img_t>
      alloc_img() override {
        auto img = std::make_shared<portal_img_t>();
        img->width = width;
        img->height = height;
        img->pixel_pitch = 4;
        img->row_pitch = width * 4;
        img->pixels.resize(static_cast<std::size_t>(img->row_pitch) * height);
        img->data = img->pixels.data();
        return img;
      }

      int
      dummy_img(platf::img_t *img) override {
        return 0;
      }

      // Nothing tells us whether the compositor's output runs in HDR, and the portal does not
      // forward it; claiming HDR here would produce tone-mapped frames labelled PQ.
      std::unique_ptr<platf::nvenc_encode_device_t>
      make_nvenc_encode_device(platf::pix_fmt_e pix_fmt) override {
        return nvenc::make_nvenc_device(pix_fmt);
      }

      bool
      is_hdr() override {
        return false;
      }

    private:
      std::unique_ptr<linux_portal::screencast_t> screencast;
      std::unique_ptr<linux_portal::capture_t> consumer;
      std::chrono::nanoseconds delay { 16ms };
    };
  }  // namespace

  bool
  portal_display_available() {
    return true;
  }

  std::shared_ptr<display_t>
  portal_display(mem_type_e hwdevice_type, const std::string &display_name, const video::config_t &config) {
    (void) display_name;

    auto display = std::make_shared<portal_display_t>();
    if (display->init(hwdevice_type, config)) {
      return nullptr;
    }

    return display;
  }

#else

  bool
  portal_display_available() {
    return false;
  }

  std::shared_ptr<display_t>
  portal_display(mem_type_e hwdevice_type, const std::string &display_name, const video::config_t &config) {
    (void) hwdevice_type;
    (void) display_name;
    (void) config;
    BOOST_LOG(warning) << "Portal capture needs libsystemd and libpipewire"sv;
    return nullptr;
  }

#endif

}  // namespace platf
