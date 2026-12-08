/**
 * @file tests/portal/pipewire_capture_probe.cpp
 * @brief Headless check for platf::linux_portal::capture_t against a private PipeWire daemon.
 *
 * The probe plays the compositor's role with a driver output stream that fills BGRA frames, then
 * consumes that node through the production capture class. No portal and no desktop involved.
 */
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

#include <spa/param/param.h>
#include <spa/param/video/format-utils.h>

#include "pipewire/pipewire.h"
#include "src/platform/linux/portal_capture.h"

namespace {

  constexpr int k_width = 320;
  constexpr int k_height = 240;
  constexpr std::uint8_t k_marker = 0x11;

  struct producer_t {
    pw_thread_loop *loop { nullptr };
    pw_context *context { nullptr };
    pw_core *core { nullptr };
    pw_stream *stream { nullptr };
    spa_hook listener {};
    pw_stream_events events {};

    std::mutex mutex;
    std::condition_variable changed;
    bool paused { false };
    std::string failure;
    std::uint32_t node_id { 0 };

    static void
    on_process(void *userdata) {
      auto *self = static_cast<producer_t *>(userdata);
      pw_buffer *buffer = pw_stream_dequeue_buffer(self->stream);
      if (!buffer) {
        return;
      }
      spa_buffer *spa_buffer = buffer->buffer;
      if (spa_buffer && spa_buffer->n_datas > 0) {
        spa_data &data = spa_buffer->datas[0];
        if (data.data && data.chunk) {
          const std::size_t stride = static_cast<std::size_t>(k_width) * 4;
          // The adapter decides the buffer size; never write past it.
          std::size_t bytes = stride * k_height;
          if (data.maxsize > 0 && bytes > data.maxsize) {
            bytes = data.maxsize;
          }
          std::memset(data.data, k_marker, bytes);
          data.chunk->offset = 0;
          data.chunk->stride = static_cast<std::int32_t>(stride);
          data.chunk->size = static_cast<std::uint32_t>(bytes);
        }
      }
      pw_stream_queue_buffer(self->stream, buffer);
    }

    static void
    on_state_changed(void *userdata, pw_stream_state, pw_stream_state state, const char *error) {
      auto *self = static_cast<producer_t *>(userdata);
      std::lock_guard lock { self->mutex };
      if (state == PW_STREAM_STATE_PAUSED || state == PW_STREAM_STATE_STREAMING) {
        self->paused = true;
      }
      else if (state == PW_STREAM_STATE_ERROR) {
        self->failure = error ? error : "producer stream failed";
      }
      self->changed.notify_all();
    }

    bool
    start(std::string *error) {
      loop = pw_thread_loop_new("pipewire-probe-producer", nullptr);
      if (!loop) {
        *error = "no thread loop";
        return false;
      }
      context = pw_context_new(pw_thread_loop_get_loop(loop), nullptr, 0);
      if (!context) {
        *error = "no context";
        return false;
      }
      core = pw_context_connect(context, nullptr, 0);
      if (!core) {
        *error = "no core";
        return false;
      }

      stream = pw_stream_new(core, "probe-video-source", pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture", nullptr));
      if (!stream) {
        *error = "no stream";
        return false;
      }

      events.version = PW_VERSION_STREAM_EVENTS;
      events.process = on_process;
      events.state_changed = on_state_changed;
      pw_stream_add_listener(stream, &listener, &events, this);

      spa_rectangle rect { k_width, k_height };
      spa_rectangle rect_min { 1, 1 };
      spa_rectangle rect_max { 4096, 4096 };
      spa_fraction fps { 30, 1 };
      std::uint8_t pod_buffer[1024];
      spa_pod_builder builder = SPA_POD_BUILDER_INIT(pod_buffer, sizeof(pod_buffer));
      const spa_pod *params[1];
      params[0] = static_cast<const spa_pod *>(spa_pod_builder_add_object(&builder,
        SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
        SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
        SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
        SPA_FORMAT_VIDEO_format, SPA_POD_Id(SPA_VIDEO_FORMAT_BGRA),
        SPA_FORMAT_VIDEO_size, SPA_POD_Rectangle(&rect),
        SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(&fps)));

      const int connected = pw_stream_connect(stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
        static_cast<pw_stream_flags>(PW_STREAM_FLAG_MAP_BUFFERS |
                                     PW_STREAM_FLAG_RT_PROCESS | PW_STREAM_FLAG_NO_CONVERT),
        params, 1);
      if (connected < 0) {
        *error = std::string { "connect failed: " } + std::strerror(-connected);
        return false;
      }

      if (pw_thread_loop_start(loop) < 0) {
        *error = "cannot start the loop";
        return false;
      }

      std::unique_lock lock { mutex };
      if (!changed.wait_for(lock, std::chrono::seconds { 5 }, [this] { return paused || !failure.empty(); })) {
        *error = "producer did not reach paused";
        return false;
      }
      if (!failure.empty()) {
        *error = failure;
        return false;
      }
      return true;
    }
  };

  bool
  wait_for_node(producer_t &producer, std::string *error) {
    // The node id is stable once the stream is linked; poll it briefly instead of racing setup.
    for (int attempt = 0; attempt < 100; ++attempt) {
      const std::uint32_t id = pw_stream_get_node_id(producer.stream);
      if (id != PW_ID_ANY && id != 0) {
        producer.node_id = id;
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds { 20 });
    }
    *error = "the producer never got a node id";
    return false;
  }

}  // namespace

int
main(int argc, char **argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  pw_init(nullptr, nullptr);

  producer_t producer;
  std::string error;
  std::uint32_t node_id = 0;
  const bool external_node = argc > 1;
  if (external_node) {
    node_id = static_cast<std::uint32_t>(std::stoul(argv[1]));
    std::printf("ok using external node id=%u\n", node_id);
  }
  else {
    if (!producer.start(&error)) {
      std::printf("FAIL producer: %s\n", error.c_str());
      return 1;
    }
    std::printf("ok producer node=%u %dx%d\n", producer.node_id, k_width, k_height);

    if (!wait_for_node(producer, &error)) {
      std::printf("FAIL: %s\n", error.c_str());
      return 1;
    }
    std::printf("ok node id=%u\n", producer.node_id);
    node_id = producer.node_id;
  }

  auto consumer = platf::linux_portal::capture_t::open(node_id, -1, k_width, k_height, &error);
  if (!consumer) {
    std::printf("FAIL open consumer: %s\n", error.c_str());
    return 1;
  }
  std::printf("ok consumer open\n");

  const auto frame = consumer->next_frame(std::chrono::milliseconds { 3000 }, &error);
  if (!frame) {
    std::printf("FAIL next_frame: %s\n", error.empty() ? "timed out" : error.c_str());
    return 1;
  }
  if (frame->width != k_width || frame->height <= 0 || frame->height > k_height || frame->pixels.empty()) {
    std::printf("FAIL frame geometry %dx%d stride=%d bytes=%zu\n", frame->width, frame->height, frame->stride,
      frame->pixels.size());
    return 1;
  }
  if (frame->pixels[0] != k_marker) {
    std::printf("FAIL frame content 0x%02x (expected 0x%02x)\n", frame->pixels[0], k_marker);
    return 1;
  }
  std::printf("ok frame %dx%d stride=%d bytes=%zu first=0x%02x\n", frame->width, frame->height, frame->stride,
    frame->pixels.size(), frame->pixels[0]);
  consumer.reset();

  if (!external_node) {
    pw_thread_loop_stop(producer.loop);
    pw_stream_destroy(producer.stream);
    pw_core_disconnect(producer.core);
    pw_context_destroy(producer.context);
    pw_thread_loop_destroy(producer.loop);
  }
  return 0;
}
