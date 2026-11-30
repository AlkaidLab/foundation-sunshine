/**
 * @file src/platform/linux/audio.cpp
 * @brief Definitions for audio control on Linux.
 */
// standard includes
#include <bitset>
#include <sstream>
#include <thread>

// lib includes
#include <boost/regex.hpp>
#include <pulse/error.h>
#include <pulse/pulseaudio.h>
#include <pulse/simple.h>

// local includes
#include "src/config.h"
#include "src/logging.h"
#include "src/mic_mixer.h"
#include "src/platform/common.h"
#include "src/thread_safe.h"

#include "mic_queue.h"
#include "mic_status.h"

namespace platf {
  using namespace std::literals;

  constexpr pa_channel_position_t position_mapping[] {
    PA_CHANNEL_POSITION_FRONT_LEFT,
    PA_CHANNEL_POSITION_FRONT_RIGHT,
    PA_CHANNEL_POSITION_FRONT_CENTER,
    PA_CHANNEL_POSITION_LFE,
    PA_CHANNEL_POSITION_REAR_LEFT,
    PA_CHANNEL_POSITION_REAR_RIGHT,
    PA_CHANNEL_POSITION_SIDE_LEFT,
    PA_CHANNEL_POSITION_SIDE_RIGHT,
    PA_CHANNEL_POSITION_TOP_FRONT_LEFT,
    PA_CHANNEL_POSITION_TOP_FRONT_RIGHT,
    PA_CHANNEL_POSITION_TOP_REAR_LEFT,
    PA_CHANNEL_POSITION_TOP_REAR_RIGHT,
  };

  namespace {
    /**
     * @brief Written by the redirect device, read by the status endpoint.
     *
     * The audio server owns the real state; this store is the thread-safe
     * snapshot surface so a request thread never touches pa_simple or the queue.
     */
    struct mic_status_store_t {
      std::mutex mutex;
      std::string active_backend;
      std::string error_code;
      bool component_available { false };
      bool device_created { false };
      std::uint64_t input_frames { 0 };
      std::uint32_t dropped_frames { 0 };
      std::int32_t last_error { 0 };
      std::uint32_t buffered_frames { 0 };
      std::uint32_t buffered_capacity { 0 };
      std::chrono::steady_clock::time_point last_input {};
      bool has_input { false };
    } mic_status_store;
  }  // namespace

  std::string
  to_string(const char *name, const std::uint8_t *mapping, int channels) {
    std::stringstream ss;

    ss << "rate=48000 sink_name="sv << name << " format=float channels="sv << channels << " channel_map="sv;
    std::for_each_n(mapping, channels - 1, [&ss](std::uint8_t pos) {
      ss << pa_channel_position_to_string(position_mapping[pos]) << ',';
    });

    ss << pa_channel_position_to_string(position_mapping[mapping[channels - 1]]);

    ss << " sink_properties=device.description="sv << name;
    auto result = ss.str();

    BOOST_LOG(debug) << "null-sink args: "sv << result;
    return result;
  }

  struct mic_attr_t: public mic_t {
    util::safe_ptr<pa_simple, pa_simple_free> mic;

    capture_e
    sample(std::vector<float> &sample_buf) override {
      auto sample_size = sample_buf.size();

      auto buf = sample_buf.data();
      int status;
      if (pa_simple_read(mic.get(), buf, sample_size * sizeof(float), &status)) {
        BOOST_LOG(error) << "pa_simple_read() failed: "sv << pa_strerror(status);

        return capture_e::error;
      }

      return capture_e::ok;
    }
  };

  std::unique_ptr<mic_t>
  microphone(const std::uint8_t *mapping, int channels, std::uint32_t sample_rate, std::uint32_t frame_size, std::string source_name) {
    auto mic = std::make_unique<mic_attr_t>();

    pa_sample_spec ss { PA_SAMPLE_FLOAT32, sample_rate, (std::uint8_t) channels };
    pa_channel_map pa_map;

    pa_map.channels = channels;
    std::for_each_n(pa_map.map, pa_map.channels, [mapping](auto &channel) mutable {
      channel = position_mapping[*mapping++];
    });

    pa_buffer_attr pa_attr = {
      .maxlength = uint32_t(-1),
      .tlength = uint32_t(-1),
      .prebuf = uint32_t(-1),
      .minreq = uint32_t(-1),
      .fragsize = uint32_t(frame_size * channels * sizeof(float))
    };

    int status;

    mic->mic.reset(
      pa_simple_new(nullptr, "sunshine", pa_stream_direction_t::PA_STREAM_RECORD, source_name.c_str(), "sunshine-record", &ss, &pa_map, &pa_attr, &status));

    if (!mic->mic) {
      auto err_str = pa_strerror(status);
      BOOST_LOG(error) << "pa_simple_new() failed: "sv << err_str;
      return nullptr;
    }

    return mic;
  }

  namespace pa {
    template <bool B, class T>
    struct add_const_helper;

    template <class T>
    struct add_const_helper<true, T> {
      using type = const std::remove_pointer_t<T> *;
    };

    template <class T>
    struct add_const_helper<false, T> {
      using type = const T *;
    };

    template <class T>
    using add_const_t = typename add_const_helper<std::is_pointer_v<T>, T>::type;

    template <class T>
    void
    pa_free(T *p) {
      pa_xfree(p);
    }

    using ctx_t = util::safe_ptr<pa_context, pa_context_unref>;
    using loop_t = util::safe_ptr<pa_mainloop, pa_mainloop_free>;
    using op_t = util::safe_ptr<pa_operation, pa_operation_unref>;
    using string_t = util::safe_ptr<char, pa_free<char>>;

    template <class T>
    using cb_simple_t = std::function<void(ctx_t::pointer, add_const_t<T> i)>;

    template <class T>
    void
    cb(ctx_t::pointer ctx, add_const_t<T> i, void *userdata) {
      auto &f = *(cb_simple_t<T> *) userdata;

      // Cannot similarly filter on eol here. Unless reported otherwise assume
      // we have no need for special filtering like cb?
      f(ctx, i);
    }

    template <class T>
    using cb_t = std::function<void(ctx_t::pointer, add_const_t<T> i, int eol)>;

    template <class T>
    void
    cb(ctx_t::pointer ctx, add_const_t<T> i, int eol, void *userdata) {
      auto &f = *(cb_t<T> *) userdata;

      // For some reason, pulseaudio calls this callback after disconnecting
      if (i && eol) {
        return;
      }

      f(ctx, i, eol);
    }

    void
    cb_i(ctx_t::pointer ctx, std::uint32_t i, void *userdata) {
      auto alarm = (safe::alarm_raw_t<int> *) userdata;

      alarm->ring(i);
    }

    void
    ctx_state_cb(ctx_t::pointer ctx, void *userdata) {
      auto &f = *(std::function<void(ctx_t::pointer)> *) userdata;

      f(ctx);
    }

    void
    success_cb(ctx_t::pointer ctx, int status, void *userdata) {
      assert(userdata != nullptr);

      auto alarm = (safe::alarm_raw_t<int> *) userdata;
      alarm->ring(status ? 0 : 1);
    }

    class server_t: public audio_control_t {
      enum ctx_event_e : int {
        ready,
        terminated,
        failed
      };

    public:
      loop_t loop;
      ctx_t ctx;
      std::string requested_sink;

      struct {
        std::uint32_t stereo = PA_INVALID_INDEX;
        std::uint32_t surround51 = PA_INVALID_INDEX;
        std::uint32_t surround71 = PA_INVALID_INDEX;
        std::uint32_t surround714 = PA_INVALID_INDEX;
      } index;

      // Virtual microphone for client -> host redirection: a null-sink whose
      // monitor source host applications can record from. The name is canonical
      // here so the module args, the playback stream and the monitor lookup
      // cannot drift apart.
      static constexpr auto k_mic_sink_name = "sink-sunshine-virtual-mic";
      // User-visible sink description. Windows has no counterpart to match: its
      // capture device is named by the VB-Cable driver, so this stays the
      // Linux-side label for the same role.
      static constexpr auto k_mic_sink_description = "Sunshine-Virtual-Microphone";
      std::uint32_t mic_sink_index = PA_INVALID_INDEX;
      util::safe_ptr<pa_simple, pa_simple_free> mic_play;
      // Default source in effect before the redirect switched it, restored on
      // release (the Linux counterpart of the Windows default-capture-device
      // swap).
      std::string mic_previous_default_source;
      // Staging queue plus writer thread: write_mic_pcm() must not block on the
      // sink (see mic_queue.h), and the writer reports a fatal error for the
      // next write_mic_pcm() call to hand back to the session.
      mic_queue::queue_t mic_queue;
      std::thread mic_writer;
      std::atomic<int> mic_write_error { 0 };

      /**
       * @brief Absorb the blocking pa_simple_write() off the shared mic thread.
       * @details Exits when the queue is stopped (device release) or when a
       *          write fails; the failure is recorded for write_mic_pcm() to
       *          report with the documented return code.
       */
      void
      mic_writer_loop() {
        std::vector<std::int16_t> frame;
        while (mic_queue.pop(frame)) {
          {
            std::lock_guard lock { mic_status_store.mutex };
            mic_status_store.buffered_frames = static_cast<std::uint32_t>(mic_queue.size());
          }
          if (!mic_play || frame.empty()) {
            continue;
          }

          int status = 0;
          if (pa_simple_write(mic_play.get(), frame.data(), frame.size() * sizeof(std::int16_t), &status)) {
            // A terminated/killed device asks the caller to reinitialize (-2);
            // anything else is a generic error (-1). Oversized frames cannot
            // come from the mixer, and are reported as a drop if they ever do.
            if (status == PA_ERR_TOOLARGE) {
              BOOST_LOG(warning) << "pa_simple_write() dropped an oversized virtual microphone frame"sv;
              continue;
            }

            const int code = (status == PA_ERR_CONNECTIONTERMINATED || status == PA_ERR_KILLED) ? -2 : -1;
            BOOST_LOG(error) << "pa_simple_write() to the virtual microphone failed: "sv << pa_strerror(status);
            {
              std::lock_guard lock { mic_status_store.mutex };
              mic_status_store.last_error = status;
              mic_status_store.error_code = code == -2 ? "stream_terminated" : "write_failed";
            }
            mic_write_error.store(code);
            return;
          }
        }
      }

      std::unique_ptr<safe::event_t<ctx_event_e>> events;
      std::unique_ptr<std::function<void(ctx_t::pointer)>> events_cb;

      std::thread worker;

      int
      init() {
        events = std::make_unique<safe::event_t<ctx_event_e>>();
        loop.reset(pa_mainloop_new());
        ctx.reset(pa_context_new(pa_mainloop_get_api(loop.get()), "sunshine"));

        events_cb = std::make_unique<std::function<void(ctx_t::pointer)>>([this](ctx_t::pointer ctx) {
          switch (pa_context_get_state(ctx)) {
            case PA_CONTEXT_READY:
              events->raise(ready);
              break;
            case PA_CONTEXT_TERMINATED:
              BOOST_LOG(debug) << "Pulseadio context terminated"sv;
              events->raise(terminated);
              break;
            case PA_CONTEXT_FAILED:
              BOOST_LOG(debug) << "Pulseadio context failed"sv;
              events->raise(failed);
              break;
            case PA_CONTEXT_CONNECTING:
              BOOST_LOG(debug) << "Connecting to pulseaudio"sv;
            case PA_CONTEXT_UNCONNECTED:
            case PA_CONTEXT_AUTHORIZING:
            case PA_CONTEXT_SETTING_NAME:
              break;
          }
        });

        pa_context_set_state_callback(ctx.get(), ctx_state_cb, events_cb.get());

        auto status = pa_context_connect(ctx.get(), nullptr, PA_CONTEXT_NOFLAGS, nullptr);
        if (status) {
          BOOST_LOG(error) << "Couldn't connect to pulseaudio: "sv << pa_strerror(status);
          return -1;
        }

        worker = std::thread {
          [](loop_t::pointer loop) {
            int retval;
            auto status = pa_mainloop_run(loop, &retval);

            if (status < 0) {
              BOOST_LOG(error) << "Couldn't run pulseaudio main loop"sv;
              return;
            }
          },
          loop.get()
        };

        auto event = events->pop();
        if (event == failed) {
          return -1;
        }

        return 0;
      }

      int
      load_null(const char *name, const std::uint8_t *channel_mapping, int channels) {
        auto alarm = safe::make_alarm<int>();

        op_t op {
          pa_context_load_module(
            ctx.get(),
            "module-null-sink",
            to_string(name, channel_mapping, channels).c_str(),
            cb_i,
            alarm.get()),
        };

        // libpulse returns null (and never runs the callback) while the context
        // is not ready; the alarm has no timeout, so waiting would hang forever.
        if (!op) {
          BOOST_LOG(error) << "Couldn't create load-module operation: "sv << pa_strerror(pa_context_errno(ctx.get()));
          return PA_INVALID_INDEX;
        }

        alarm->wait();
        return *alarm->status();
      }

      int
      unload_null(std::uint32_t i) {
        if (i == PA_INVALID_INDEX) {
          return 0;
        }

        auto alarm = safe::make_alarm<int>();

        op_t op {
          pa_context_unload_module(ctx.get(), i, success_cb, alarm.get())
        };

        if (!op) {
          BOOST_LOG(error) << "Couldn't create unload-module operation: "sv << pa_strerror(pa_context_errno(ctx.get()));
          return -1;
        }

        alarm->wait();

        if (*alarm->status()) {
          BOOST_LOG(error) << "Couldn't unload null-sink with index ["sv << i << "]: "sv << pa_strerror(pa_context_errno(ctx.get()));
          return -1;
        }

        return 0;
      }

      std::optional<sink_t>
      sink_info() override {
        constexpr auto stereo = "sink-sunshine-stereo";
        constexpr auto surround51 = "sink-sunshine-surround51";
        constexpr auto surround71 = "sink-sunshine-surround71";
        constexpr auto surround714 = "sink-sunshine-surround714";

        auto alarm = safe::make_alarm<int>();

        sink_t sink;

        // Count of all virtual sinks that are created by us
        int nullcount = 0;

        cb_t<pa_sink_info *> f = [&](ctx_t::pointer ctx, const pa_sink_info *sink_info, int eol) {
          if (!sink_info) {
            if (!eol) {
              BOOST_LOG(error) << "Couldn't get pulseaudio sink info: "sv << pa_strerror(pa_context_errno(ctx));

              alarm->ring(-1);
            }

            alarm->ring(0);
            return;
          }

          // Ensure Sunshine won't create a sink that already exists.
          if (!std::strcmp(sink_info->name, stereo)) {
            index.stereo = sink_info->owner_module;

            ++nullcount;
          }
          else if (!std::strcmp(sink_info->name, surround51)) {
            index.surround51 = sink_info->owner_module;

            ++nullcount;
          }
          else if (!std::strcmp(sink_info->name, surround71)) {
            index.surround71 = sink_info->owner_module;

            ++nullcount;
          }
          else if (!std::strcmp(sink_info->name, surround714)) {
            index.surround714 = sink_info->owner_module;

            ++nullcount;
          }
        };

        op_t op { pa_context_get_sink_info_list(ctx.get(), cb<pa_sink_info *>, &f) };

        if (!op) {
          BOOST_LOG(error) << "Couldn't create card info operation: "sv << pa_strerror(pa_context_errno(ctx.get()));

          return std::nullopt;
        }

        alarm->wait();

        if (*alarm->status()) {
          return std::nullopt;
        }

        auto sink_name = get_default_sink_name();
        sink.host = sink_name;

        if (index.stereo == PA_INVALID_INDEX) {
          index.stereo = load_null(stereo, speaker::map_stereo, sizeof(speaker::map_stereo));
          if (index.stereo == PA_INVALID_INDEX) {
            BOOST_LOG(warning) << "Couldn't create virtual sink for stereo: "sv << pa_strerror(pa_context_errno(ctx.get()));
          }
          else {
            ++nullcount;
          }
        }

        if (index.surround51 == PA_INVALID_INDEX) {
          index.surround51 = load_null(surround51, speaker::map_surround51, sizeof(speaker::map_surround51));
          if (index.surround51 == PA_INVALID_INDEX) {
            BOOST_LOG(warning) << "Couldn't create virtual sink for surround-51: "sv << pa_strerror(pa_context_errno(ctx.get()));
          }
          else {
            ++nullcount;
          }
        }

        if (index.surround71 == PA_INVALID_INDEX) {
          index.surround71 = load_null(surround71, speaker::map_surround71, sizeof(speaker::map_surround71));
          if (index.surround71 == PA_INVALID_INDEX) {
            BOOST_LOG(warning) << "Couldn't create virtual sink for surround-71: "sv << pa_strerror(pa_context_errno(ctx.get()));
          }
          else {
            ++nullcount;
          }
        }

        if (index.surround714 == PA_INVALID_INDEX) {
          index.surround714 = load_null(surround714, speaker::map_surround714, sizeof(speaker::map_surround714));
          if (index.surround714 == PA_INVALID_INDEX) {
            BOOST_LOG(warning) << "Couldn't create virtual sink for surround-714: "sv << pa_strerror(pa_context_errno(ctx.get()));
          }
          else {
            ++nullcount;
          }
        }

        if (sink_name.empty()) {
          BOOST_LOG(warning) << "Couldn't find an active default sink. Continuing with virtual audio only."sv;
        }

        if (index.stereo != PA_INVALID_INDEX && index.surround51 != PA_INVALID_INDEX && index.surround71 != PA_INVALID_INDEX) {
          sink.null = std::make_optional(sink_t::null_t {
            stereo,
            surround51,
            surround71,
            index.surround714 != PA_INVALID_INDEX ? surround714 : "" });
        }

        return std::make_optional(std::move(sink));
      }

      std::string
      get_default_sink_name() {
        std::string sink_name;
        auto alarm = safe::make_alarm<int>();

        cb_simple_t<pa_server_info *> server_f = [&](ctx_t::pointer ctx, const pa_server_info *server_info) {
          if (!server_info) {
            BOOST_LOG(error) << "Couldn't get pulseaudio server info: "sv << pa_strerror(pa_context_errno(ctx));
            alarm->ring(-1);
          }

          if (server_info->default_sink_name) {
            sink_name = server_info->default_sink_name;
          }
          alarm->ring(0);
        };

        op_t server_op { pa_context_get_server_info(ctx.get(), cb<pa_server_info *>, &server_f) };
        if (!server_op) {
          // Returning the empty name is the documented "no default" answer and
          // matches the failure path of the callback above.
          BOOST_LOG(error) << "Couldn't create server-info operation: "sv << pa_strerror(pa_context_errno(ctx.get()));
          return sink_name;
        }

        alarm->wait();
        // No need to check status. If it failed just return default name.
        return sink_name;
      }

      std::string
      get_default_source_name() {
        std::string source_name;
        auto alarm = safe::make_alarm<int>();

        cb_simple_t<pa_server_info *> server_f = [&](ctx_t::pointer ctx, const pa_server_info *server_info) {
          if (!server_info) {
            BOOST_LOG(error) << "Couldn't get pulseaudio server info: "sv << pa_strerror(pa_context_errno(ctx));
            alarm->ring(-1);
            return;
          }

          if (server_info->default_source_name) {
            source_name = server_info->default_source_name;
          }
          alarm->ring(0);
        };

        op_t server_op { pa_context_get_server_info(ctx.get(), cb<pa_server_info *>, &server_f) };
        if (!server_op) {
          BOOST_LOG(error) << "Couldn't create server-info operation: "sv << pa_strerror(pa_context_errno(ctx.get()));
          return source_name;
        }

        alarm->wait();
        return source_name;
      }

      bool
      set_default_source_name(const std::string &source_name) {
        if (source_name.empty()) {
          return false;
        }

        auto alarm = safe::make_alarm<int>();

        op_t op {
          pa_context_set_default_source(ctx.get(), source_name.c_str(), success_cb, alarm.get())
        };

        if (!op) {
          BOOST_LOG(warning) << "Couldn't create set default-source operation: "sv << pa_strerror(pa_context_errno(ctx.get()));
          return false;
        }

        alarm->wait();

        if (*alarm->status()) {
          BOOST_LOG(warning) << "Couldn't set the default pulseaudio source to ["sv << source_name
                             << "]: "sv << pa_strerror(pa_context_errno(ctx.get()));
          return false;
        }

        return true;
      }

      std::string
      get_monitor_name(const std::string &sink_name) {
        std::string monitor_name;
        auto alarm = safe::make_alarm<int>();

        if (sink_name.empty()) {
          return monitor_name;
        }

        cb_t<pa_sink_info *> sink_f = [&](ctx_t::pointer ctx, const pa_sink_info *sink_info, int eol) {
          if (!sink_info) {
            if (!eol) {
              BOOST_LOG(error) << "Couldn't get pulseaudio sink info for ["sv << sink_name
                               << "]: "sv << pa_strerror(pa_context_errno(ctx));
              alarm->ring(-1);
            }

            alarm->ring(0);
            return;
          }

          monitor_name = sink_info->monitor_source_name;
        };

        op_t sink_op { pa_context_get_sink_info_by_name(ctx.get(), sink_name.c_str(), cb<pa_sink_info *>, &sink_f) };

        alarm->wait();
        // No need to check status. If it failed just return default name.
        BOOST_LOG(info) << "Found default monitor by name: "sv << monitor_name;
        return monitor_name;
      }

      std::unique_ptr<mic_t>
      microphone(const std::uint8_t *mapping, int channels, std::uint32_t sample_rate, std::uint32_t frame_size, bool continuous_audio) override {
        // Sink choice priority:
        // 1. Config sink
        // 2. Last sink swapped to (Usually virtual in this case)
        // 3. Default Sink
        // An attempt was made to always use default to match the switching mechanic,
        // but this happens right after the swap so the default returned by PA was not
        // the new one just set!
        auto sink_name = config::audio.sink;
        if (sink_name.empty()) {
          sink_name = requested_sink;
        }
        if (sink_name.empty()) {
          sink_name = get_default_sink_name();
        }

        return ::platf::microphone(mapping, channels, sample_rate, frame_size, get_monitor_name(sink_name));
      }

      bool
      is_sink_available(const std::string &sink) override {
        BOOST_LOG(warning) << "audio_control_t::is_sink_available() unimplemented: "sv << sink;
        return true;
      }

      int
      set_sink(const std::string &sink) override {
        auto alarm = safe::make_alarm<int>();

        BOOST_LOG(info) << "Setting default sink to: ["sv << sink << "]"sv;
        op_t op {
          pa_context_set_default_sink(
            ctx.get(),
            sink.c_str(),
            success_cb,
            alarm.get()),
        };

        if (!op) {
          BOOST_LOG(error) << "Couldn't create set default-sink operation: "sv << pa_strerror(pa_context_errno(ctx.get()));
          return -1;
        }

        alarm->wait();
        if (*alarm->status()) {
          BOOST_LOG(error) << "Couldn't set default-sink ["sv << sink << "]: "sv << pa_strerror(pa_context_errno(ctx.get()));

          return -1;
        }

        requested_sink = sink;

        return 0;
      }

      bool
      has_assigned_sink() override {
        return !requested_sink.empty();
      }

      bool
      restore_sink_if_assigned(const std::string &sink) override {
        if (requested_sink.empty()) {
          return false;
        }

        // Only restore when this controller still owns the default: a user who
        // picked another sink mid-stream must keep their choice.
        const auto current = get_default_sink_name();
        const bool owns_default = !current.empty() && current == requested_sink;
        const auto assigned = std::move(requested_sink);
        requested_sink.clear();
        if (!owns_default) {
          BOOST_LOG(info) << "Default sink changed to ["sv << current << "] outside Sunshine; leaving it alone"sv;
          return true;
        }
        if (sink.empty() || sink == assigned) {
          return true;
        }
        const int status = set_sink(sink);
        // Handing the default back releases ownership: the next switch records
        // the restored sink as the pre-stream default instead of re-restoring it.
        requested_sink.clear();
        return status == 0;
      }

      int
      write_mic_pcm(const std::int16_t *samples, std::size_t frame_count) override {
        if (!mic_play) {
          return -1;
        }
        if (!samples || frame_count == 0) {
          return 0;
        }

        // A fatal writer error is surfaced here so the caller keeps its
        // reinitialize contract (and -2 still releases the sink).
        if (const int error = mic_write_error.exchange(0); error != 0) {
          if (error == -2) {
            release_mic_redirect_device();
          }
          return error;
        }

        // Never block the shared mixer thread on the sink: the writer thread
        // owns the blocking write and a full queue is the documented drop
        // (the Linux equivalent of the Windows endpoint padding check).
        if (!mic_queue.push(samples, frame_count)) {
          std::lock_guard lock { mic_status_store.mutex };
          mic_status_store.dropped_frames += static_cast<std::uint32_t>(frame_count);
          return 0;
        }

        {
          std::lock_guard lock { mic_status_store.mutex };
          mic_status_store.input_frames += frame_count;
          mic_status_store.buffered_frames = static_cast<std::uint32_t>(mic_queue.size());
          mic_status_store.buffered_capacity = static_cast<std::uint32_t>(mic_queue.capacity());
          mic_status_store.last_input = std::chrono::steady_clock::now();
          mic_status_store.has_input = true;
        }

        // Matches the Windows backend: report the number of bytes handed over.
        return static_cast<int>(frame_count * sizeof(std::int16_t));
      }

      int
      init_mic_redirect_device() override {
        // Honour the shared key exactly as the Windows backend does:
        // "disabled" refuses the redirect. The USB/IP backend has no Linux
        // counterpart, so "auto"/"usbip_experimental" fall back to this
        // null-sink path (the Linux equivalent of the VB-Cable backend).
        if (config::audio.microphone_redirect_backend == "disabled") {
          BOOST_LOG(info) << "Client microphone redirection backend is disabled"sv;
          std::lock_guard lock { mic_status_store.mutex };
          mic_status_store.active_backend.clear();
          mic_status_store.error_code = "disabled_by_config";
          mic_status_store.component_available = true;
          return -1;
        }

        if (mic_sink_index != PA_INVALID_INDEX && mic_play) {
          return 0;
        }

        release_mic_redirect_device();

        // A null-sink doubles as the virtual microphone: host applications
        // record from its monitor source, and whatever this process plays
        // into the sink shows up there.
        const std::string args =
          std::string { "rate=" } + std::to_string(mic_mixer::sample_rate) +
          " sink_name=" + k_mic_sink_name +
          " format=float channels=1 channel_map=mono "
          "sink_properties=device.description=" +
          std::string { k_mic_sink_description };
        auto alarm = safe::make_alarm<int>();

        op_t op {
          pa_context_load_module(
            ctx.get(),
            "module-null-sink",
            args.c_str(),
            cb_i,
            alarm.get()),
        };

        if (!op) {
          BOOST_LOG(error) << "Couldn't create load-module operation: "sv << pa_strerror(pa_context_errno(ctx.get()));
          return -1;
        }

        alarm->wait();
        mic_sink_index = static_cast<std::uint32_t>(*alarm->status());
        if (mic_sink_index == PA_INVALID_INDEX) {
          BOOST_LOG(error) << "Couldn't load the virtual microphone null-sink: "sv << pa_strerror(pa_context_errno(ctx.get()));
          std::lock_guard lock { mic_status_store.mutex };
          mic_status_store.error_code = "load_module_failed";
          mic_status_store.component_available = true;
          return -1;
        }

        pa_sample_spec ss { PA_SAMPLE_S16LE, mic_mixer::sample_rate, 1 };
        pa_channel_map pa_map;
        pa_channel_map_init_mono(&pa_map);

        pa_buffer_attr pa_attr = {
          .maxlength = uint32_t(-1),
          .tlength = uint32_t(-1),
          .prebuf = uint32_t(-1),
          .minreq = uint32_t(-1),
          .fragsize = uint32_t(-1)
        };

        int status;
        mic_play.reset(
          pa_simple_new(nullptr, "sunshine", pa_stream_direction_t::PA_STREAM_PLAYBACK, k_mic_sink_name, "sunshine-mic-write", &ss, &pa_map, &pa_attr, &status));

        if (!mic_play) {
          BOOST_LOG(error) << "Couldn't open the virtual microphone playback stream: "sv << pa_strerror(status);
          {
            std::lock_guard lock { mic_status_store.mutex };
            mic_status_store.error_code = "playback_stream_failed";
            mic_status_store.last_error = status;
            mic_status_store.component_available = true;
          }
          unload_null(mic_sink_index);
          mic_sink_index = PA_INVALID_INDEX;
          return -1;
        }

        // Host applications record from the default source unless the user picks
        // one explicitly, so point the default at our monitor source while the
        // redirect is active and put the previous one back on release - the
        // Linux counterpart of the Windows backend switching the default capture
        // device to VB-Cable and restoring it. Any PulseAudio/PipeWire session
        // supports this, so it is not desktop-specific.
        const auto monitor_name = get_monitor_name(k_mic_sink_name);
        if (!monitor_name.empty()) {
          const auto previous = get_default_source_name();
          if (previous != monitor_name && set_default_source_name(monitor_name)) {
            mic_previous_default_source = previous;
            if (previous.empty()) {
              BOOST_LOG(info) << "Client microphone redirect: default source is now "sv << monitor_name;
            }
            else {
              BOOST_LOG(info) << "Client microphone redirect: default source is now "sv << monitor_name
                              << " (was "sv << previous << ")"sv;
            }
          }
          else if (previous == monitor_name) {
            // Already ours (e.g. a previous run left it); nothing to restore.
            mic_previous_default_source.clear();
          }
        }

        BOOST_LOG(info) << "Virtual microphone ready ("sv << k_mic_sink_name << ")"sv;

        // Start the staging writer last: it takes over the blocking writes that
        // write_mic_pcm() must not perform on the shared mixer thread.
        mic_queue.reset();
        mic_write_error.store(0);
        mic_writer = std::thread([this] { mic_writer_loop(); });
        {
          std::lock_guard lock { mic_status_store.mutex };
          mic_status_store.active_backend = "pulse_null_sink";
          mic_status_store.error_code.clear();
          mic_status_store.last_error = 0;
          mic_status_store.component_available = true;
          mic_status_store.device_created = true;
          mic_status_store.buffered_frames = 0;
          mic_status_store.buffered_capacity = static_cast<std::uint32_t>(mic_queue.capacity());
        }
        return 0;
      }

      void
      release_mic_redirect_device() override {
        // Stop and join the writer before the stream it writes to goes away.
        mic_queue.stop();
        if (mic_writer.joinable()) {
          mic_writer.join();
        }
        mic_write_error.store(0);

        mic_play.reset();

        if (mic_sink_index != PA_INVALID_INDEX) {
          unload_null(mic_sink_index);
          mic_sink_index = PA_INVALID_INDEX;
        }

        if (!mic_previous_default_source.empty()) {
          if (set_default_source_name(mic_previous_default_source)) {
            BOOST_LOG(info) << "Client microphone redirect: default source restored to "sv
                            << mic_previous_default_source;
          }
          mic_previous_default_source.clear();
        }

        std::lock_guard lock { mic_status_store.mutex };
        mic_status_store.active_backend.clear();
        mic_status_store.error_code.clear();
        mic_status_store.device_created = false;
        mic_status_store.buffered_frames = 0;
      }

      ~server_t() override {
        mic_queue.stop();
        if (mic_writer.joinable()) {
          mic_writer.join();
        }

        unload_null(index.stereo);
        unload_null(index.surround51);
        unload_null(index.surround71);
        unload_null(index.surround714);
        unload_null(mic_sink_index);

        if (worker.joinable()) {
          pa_context_disconnect(ctx.get());

          KITTY_WHILE_LOOP(auto event = events->pop(), event != terminated && event != failed, {
            event = events->pop();
          })

          pa_mainloop_quit(loop.get(), 0);
          worker.join();
        }
      }
    };
  }  // namespace pa

  std::unique_ptr<audio_control_t>
  audio_control() {
    auto audio = std::make_unique<pa::server_t>();

    if (audio->init()) {
      return nullptr;
    }

    return audio;
  }

  std::unique_ptr<deinit_t>
  init_audio_thread() {
    return std::make_unique<deinit_t>();
  }
  linux_mic_redirect_status_t
  linux_mic_redirect_status() {
    linux_mic_redirect_status_t result;
    result.configured_backend = config::audio.microphone_redirect_backend;

    std::lock_guard lock { mic_status_store.mutex };
    result.active_backend = mic_status_store.active_backend;
    result.error_code = mic_status_store.error_code;
    result.component_available = mic_status_store.component_available;
    result.device_created = mic_status_store.device_created;
    result.online = mic_status_store.device_created && !mic_status_store.active_backend.empty();
    result.buffered_frames = mic_status_store.buffered_frames;
    result.buffered_capacity = mic_status_store.buffered_capacity;
    result.input_frames = mic_status_store.input_frames;
    result.dropped_frames = mic_status_store.dropped_frames;
    result.last_error = mic_status_store.last_error;

    if (mic_status_store.has_input) {
      const auto elapsed = std::chrono::steady_clock::now() - mic_status_store.last_input;
      result.input_active_ms = std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
      result.host_streaming = result.input_active_ms <= 2000;
    }

    if (!result.error_code.empty()) {
      result.state = "error";
    }
    else if (result.configured_backend == "disabled") {
      result.state = "disabled";
    }
    else if (result.device_created) {
      result.state = "active";
    }
    else {
      result.state = "absent";
    }

    return result;
  }

}  // namespace platf
