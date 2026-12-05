/**
 * @file src/platform/linux/portal_capture.cpp
 * @brief PipeWire frame consumer for portal ScreenCast sessions (see the header).
 */
#include "src/platform/linux/portal_capture.h"

#include <condition_variable>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#if defined(SUNSHINE_HAVE_PIPEWIRE)

  #include <pipewire/pipewire.h>
  #include <spa/buffer/buffer.h>
  #include <spa/param/param.h>
  #include <spa/param/video/format-utils.h>

namespace platf::linux_portal {

  namespace {
    constexpr auto k_connect_timeout = std::chrono::seconds { 5 };

    void
    init_pipewire_once() {
      static std::once_flag once;
      std::call_once(once, []() { pw_init(nullptr, nullptr); });
    }
  }  // namespace

  struct capture_t::impl_t {
    pw_thread_loop *loop { nullptr };
    pw_context *context { nullptr };
    pw_core *core { nullptr };
    pw_stream *stream { nullptr };
    spa_hook stream_listener {};
    int width { 0 };
    int height { 0 };

    std::mutex mutex;
    std::condition_variable frame_ready;
    std::condition_variable state_changed;
    std::deque<captured_frame_t> frames;
    std::string failure;
    bool paused { false };

    ~impl_t() {
      // Join the loop first: PipeWire objects must not be destroyed while their loop runs.
      if (loop) {
        pw_thread_loop_stop(loop);
      }
      if (stream) {
        pw_stream_destroy(stream);
      }
      if (core) {
        pw_core_disconnect(core);
      }
      if (context) {
        pw_context_destroy(context);
      }
      if (loop) {
        pw_thread_loop_destroy(loop);
      }
    }

    void
    on_process() {
      pw_buffer *buffer = pw_stream_dequeue_buffer(stream);
      if (!buffer || !buffer->buffer) {
        if (buffer) {
          pw_stream_queue_buffer(stream, buffer);
        }
        return;
      }

      spa_buffer *spa_buffer = buffer->buffer;
      spa_data *data = spa_buffer->n_datas > 0 ? &spa_buffer->datas[0] : nullptr;
      if (!data || !data->data || !data->chunk) {
        pw_stream_queue_buffer(stream, buffer);
        return;
      }

      const int stride = data->chunk->stride > 0 ? data->chunk->stride : (width * 4);
      const int rows = stride > 0 ? static_cast<int>(data->chunk->size) / stride : 0;
      if (rows <= 0) {
        pw_stream_queue_buffer(stream, buffer);
        return;
      }

      captured_frame_t frame;
      frame.width = width;
      frame.height = rows < height ? rows : height;
      frame.stride = stride;
      frame.pixels.resize(static_cast<std::size_t>(stride) * frame.height);
      std::memcpy(frame.pixels.data(), static_cast<const std::uint8_t *>(data->data) + data->chunk->offset,
        frame.pixels.size());

      pw_stream_queue_buffer(stream, buffer);

      {
        std::lock_guard lock { mutex };
        // A slow consumer gets the newest frame, not a growing backlog.
        if (frames.size() >= 2) {
          frames.pop_front();
        }
        frames.push_back(std::move(frame));
      }
      frame_ready.notify_one();
    }

    static void
    on_process_cb(void *userdata) {
      static_cast<impl_t *>(userdata)->on_process();
    }

    static void
    on_state_changed_cb(void *userdata, pw_stream_state old, pw_stream_state state, const char *error) {
      auto *self = static_cast<impl_t *>(userdata);
      if (state == PW_STREAM_STATE_PAUSED) {
        std::lock_guard lock { self->mutex };
        self->paused = true;
        self->state_changed.notify_all();
      }
      else if (state == PW_STREAM_STATE_ERROR) {
        std::lock_guard lock { self->mutex };
        self->failure = error ? error : "PipeWire stream failed";
        self->state_changed.notify_all();
        self->frame_ready.notify_all();
      }
      (void) old;
    }

    pw_stream_events events {};
  };

  capture_t::capture_t():
      impl { std::make_unique<impl_t>() } {}

  capture_t::~capture_t() = default;

  std::unique_ptr<capture_t>
  capture_t::open(std::uint32_t node_id, int remote_fd, int width, int height, std::string *error) {
    init_pipewire_once();

    std::unique_ptr<capture_t> capture { new capture_t {} };
    auto &impl = *capture->impl;
    impl.width = width;
    impl.height = height;

    impl.loop = pw_thread_loop_new("sunshine-portal-capture", nullptr);
    if (!impl.loop) {
      if (error) {
        *error = "cannot create a PipeWire thread loop";
      }
      return nullptr;
    }

    impl.context = pw_context_new(pw_thread_loop_get_loop(impl.loop), nullptr, 0);
    if (!impl.context) {
      if (error) {
        *error = "cannot create a PipeWire context";
      }
      return nullptr;
    }

    // A portal descriptor already names the daemon the compositor feeds; the plain connection is
    // for tests and for the whole-desktop fallback where we talk to the user's own daemon.
    if (remote_fd >= 0) {
      impl.core = pw_context_connect_fd(impl.context, remote_fd, nullptr, 0);
    }
    else {
      impl.core = pw_context_connect(impl.context, nullptr, 0);
    }
    if (!impl.core) {
      if (error) {
        *error = remote_fd >= 0 ? "cannot connect to the portal's PipeWire daemon" : "cannot connect to the PipeWire daemon";
      }
      return nullptr;
    }

    pw_properties *props = pw_properties_new(
      PW_KEY_MEDIA_TYPE, "Video",
      PW_KEY_MEDIA_CATEGORY, "Capture",
      PW_KEY_MEDIA_ROLE, "Screen",
      nullptr);
    impl.stream = pw_stream_new(impl.core, "sunshine-screen-capture", props);
    if (!impl.stream) {
      if (error) {
        *error = "cannot create a PipeWire stream";
      }
      return nullptr;
    }

    impl.events.version = PW_VERSION_STREAM_EVENTS;
    impl.events.process = impl_t::on_process_cb;
    impl.events.state_changed = impl_t::on_state_changed_cb;
    pw_stream_add_listener(impl.stream, &impl.stream_listener, &impl.events, &impl);

    spa_rectangle rect { static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height) };
    spa_rectangle rect_min { 1, 1 };
    spa_rectangle rect_max { 16384, 16384 };
    spa_fraction fps { 0, 1 };

    std::uint8_t pod_buffer[1024];
    spa_pod_builder builder = SPA_POD_BUILDER_INIT(pod_buffer, sizeof(pod_buffer));
    const spa_pod *params[1];
    params[0] = static_cast<const spa_pod *>(spa_pod_builder_add_object(&builder,
      SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
      SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
      SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
      SPA_FORMAT_VIDEO_format, SPA_POD_Id(SPA_VIDEO_FORMAT_BGRA),
      SPA_FORMAT_VIDEO_size, SPA_POD_Rectangle(&rect)));

    const int connected = pw_stream_connect(
      impl.stream,
      PW_DIRECTION_INPUT,
      node_id,
      static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS),
      params, 1);
    if (connected < 0) {
      if (error) {
        *error = std::string { "cannot connect to PipeWire node " } + std::to_string(node_id) + ": " +
                 std::strerror(-connected);
      }
      return nullptr;
    }

    if (pw_thread_loop_start(impl.loop) < 0) {
      if (error) {
        *error = "cannot start the PipeWire thread loop";
      }
      return nullptr;
    }

    std::unique_lock lock { impl.mutex };
    if (!impl.state_changed.wait_for(lock, k_connect_timeout, [&impl] { return impl.paused || !impl.failure.empty(); })) {
      if (error) {
        *error = "PipeWire did not reach the paused state";
      }
      return nullptr;
    }
    if (!impl.failure.empty()) {
      if (error) {
        *error = impl.failure;
      }
      return nullptr;
    }

    return capture;
  }

  std::optional<captured_frame_t>
  capture_t::next_frame(std::chrono::milliseconds timeout, std::string *error) {
    std::unique_lock lock { impl->mutex };
    const bool ready = impl->frame_ready.wait_for(lock, timeout, [this] { return !impl->frames.empty() || !impl->failure.empty(); });
    if (!ready) {
      return std::nullopt;
    }
    if (!impl->failure.empty()) {
      if (error) {
        *error = impl->failure;
      }
      return std::nullopt;
    }

    captured_frame_t frame = std::move(impl->frames.front());
    impl->frames.pop_front();
    return frame;
  }

}  // namespace platf::linux_portal

#else  // SUNSHINE_HAVE_PIPEWIRE

namespace platf::linux_portal {
  struct capture_t::impl_t {};

  capture_t::capture_t() = default;
  capture_t::~capture_t() = default;

  std::unique_ptr<capture_t>
  capture_t::open(std::uint32_t, int, int, int, std::string *error) {
    if (error) {
      *error = "built without libpipewire";
    }
    return nullptr;
  }

  std::optional<captured_frame_t>
  capture_t::next_frame(std::chrono::milliseconds, std::string *error) {
    if (error) {
      *error = "built without libpipewire";
    }
    return std::nullopt;
  }
}  // namespace platf::linux_portal

#endif  // SUNSHINE_HAVE_PIPEWIRE
