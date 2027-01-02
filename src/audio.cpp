/**
 * @file src/audio.cpp
 * @brief Definitions for audio capture and encoding.
 */
// standard includes
#include <algorithm>
#include <optional>
#include <thread>

// lib includes
#include <opus/opus_multistream.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/frame.h>
#include <libavutil/mem.h>
#include <libavutil/opt.h>
#include <libavutil/samplefmt.h>
}

// local includes
#include "audio.h"
#include "audio_default_wait.h"
#include "audio_sink_plan.h"
#include "audio_sink_switch.h"
#include "config.h"
#include "globals.h"
#include "logging.h"
#include "platform/common.h"
#include "thread_safe.h"
#include "utility.h"

namespace audio {
  using namespace std::literals;
  using opus_t = util::safe_ptr<OpusMSEncoder, opus_multistream_encoder_destroy>;
  using sample_queue_t = std::shared_ptr<safe::queue_t<std::vector<float>>>;

  namespace {
    void
    free_avcodec_ctx(AVCodecContext *ctx) {
      avcodec_free_context(&ctx);
    }
    void
    free_avframe(AVFrame *f) {
      av_frame_free(&f);
    }
    void
    free_avpacket(AVPacket *p) {
      av_packet_free(&p);
    }
    using avcodec_ctx_t = util::safe_ptr<AVCodecContext, free_avcodec_ctx>;
    using avframe_t = util::safe_ptr<AVFrame, free_avframe>;
    using avpacket_t = util::safe_ptr<AVPacket, free_avpacket>;

    // Format an FFmpeg error code into a Boost.Log error line. Centralised so
    // callers don't sprinkle 4-line ebuf/av_strerror snippets everywhere.
    void
    log_av_error(const char *codec_name, const char *what, int err) {
      char ebuf[128] {};
      av_strerror(err, ebuf, sizeof(ebuf));
      BOOST_LOG(error) << codec_name << ' ' << what << ": "sv << ebuf;
    }

    // Build an AVChannelLayout for the supported speaker counts. Returns
    // true on success; on failure the layout is left zero-initialised and
    // false is returned so the caller can bail with a sensible log.
    bool
    make_channel_layout(int channels, AVChannelLayout &out) {
      switch (channels) {
        case 2:
          out = AV_CHANNEL_LAYOUT_STEREO;
          return true;
        case 6:
          out = AV_CHANNEL_LAYOUT_5POINT1;
          return true;
        default:
          // av_channel_layout_default mirrors FFmpeg's own fallback.
          av_channel_layout_default(&out, channels);
          return out.nb_channels == channels;
      }
    }

    // Drain all packets currently available from the encoder and forward
    // them to the audio packet queue. Used both inside the encode loop and
    // during flush. Returns false on a fatal libav error (caller should
    // packets->stop() and exit); true otherwise (including on EAGAIN/EOF).
    template <typename Packets>
    bool
    drain_packets(AVCodecContext *ctx, AVPacket *pkt, Packets &packets,
      std::uint64_t channel_data, const char *codec_name) {
      while (true) {
        int err = avcodec_receive_packet(ctx, pkt);
        if (err == AVERROR(EAGAIN) || err == AVERROR_EOF) {
          return true;
        }
        if (err < 0) {
          log_av_error(codec_name, "avcodec_receive_packet", err);
          return false;
        }
        buffer_t out { (std::size_t) pkt->size };
        std::memcpy(out.begin(), pkt->data, pkt->size);
        packets->raise(channel_data, std::move(out));
        av_packet_unref(pkt);
      }
    }

    // Pack a signed 16-bit sample as two little-endian bytes. Used by the
    // PCM_S16 path so we don't reinterpret_cast a uint8_t buffer to int16_t*
    // (alignment + endian UB) and to keep the inner loop one line.
    inline void
    write_s16le(uint8_t *dst, int16_t v) {
      const uint16_t u = static_cast<uint16_t>(v);
      dst[0] = static_cast<uint8_t>(u & 0xFF);
      dst[1] = static_cast<uint8_t>((u >> 8) & 0xFF);
    }
  }  // namespace

  // Encodes one Sunshine audio capture stream as AC3 / E-AC3 (passthrough to a
  // bit-perfect decoder on the client). Returns true if encoding ran to
  // completion (capture queue drained); false if encoder init failed. The
  // codec is already negotiated via RTSP, so the caller MUST stop the audio
  // stream on failure -- silently downgrading to Opus would feed the client's
  // AC3 decoder Opus bytes and produce noise.
  static bool
  encodeThreadFFmpeg(sample_queue_t samples,
    const opus_stream_config_t &stream,
    const config_t &config,
    std::uint64_t channel_data) {
    auto packets = mail::man->queue<packet_t>(mail::audio_packets);

    enum AVCodecID codec_id = (config.codec == CODEC_EAC3) ? AV_CODEC_ID_EAC3 : AV_CODEC_ID_AC3;
    const char *codec_name = (codec_id == AV_CODEC_ID_EAC3) ? "E-AC3" : "AC3";

    // AC3 / E-AC3 max 6 channels (5.1). Refuse 7.1+ for now.
    if (stream.channelCount > 6) {
      BOOST_LOG(error) << codec_name << " encoder: capture has "sv << stream.channelCount
                       << " channels but AC3 only supports up to 5.1; audio stream will be stopped."sv;
      return false;
    }

    const AVCodec *codec = avcodec_find_encoder(codec_id);
    if (!codec) {
      BOOST_LOG(error) << codec_name << " encoder not available in linked FFmpeg; audio stream will be stopped."sv;
      return false;
    }

    avcodec_ctx_t ctx { avcodec_alloc_context3(codec) };
    if (!ctx) {
      BOOST_LOG(error) << "Failed to allocate "sv << codec_name << " encoder context"sv;
      return false;
    }

    ctx->sample_rate = stream.sampleRate;
    ctx->sample_fmt = AV_SAMPLE_FMT_FLTP;
    if (!make_channel_layout(stream.channelCount, ctx->ch_layout)) {
      BOOST_LOG(error) << codec_name << " unsupported channel count: "sv << stream.channelCount;
      return false;
    }

    // Pick a sane bitrate: client value if provided, else codec defaults.
    int bit_rate = config.bitrate;
    if (bit_rate <= 0) {
      bit_rate = (stream.channelCount >= 6) ? 448000 :
                 (stream.channelCount == 2) ? 192000 :
                                              96000;
    }
    // Clamp against codec spec maximum so a malicious / mis-configured client
    // can't ask for a bitrate that would produce a frame larger than the
    // per-shard buffer in stream.cpp (sized via MAX_AUDIO_PACKET_SIZE).
    //
    //   AC3 spec  (ATSC A/52):  640 kbps hard maximum
    //   E-AC3:                  Sunshine policy ceiling 384 kbps for raw PT
    //                           (well under spec's 6.144 Mbps; matches the
    //                            kEac3MaxFrameBytes entry in stream.cpp's
    //                            audio_payload table — keep them in sync).
    constexpr int kAc3MaxBitrate = 640000;
    constexpr int kEac3MaxBitrate = 384000;
    const int spec_max = (codec_id == AV_CODEC_ID_EAC3) ? kEac3MaxBitrate : kAc3MaxBitrate;
    if (bit_rate > spec_max) {
      BOOST_LOG(warning) << codec_name << " requested bitrate "sv << bit_rate
                         << " bps exceeds spec max "sv << spec_max
                         << " bps; clamping to keep frame size within shard buffer."sv;
      bit_rate = spec_max;
    }
    ctx->bit_rate = bit_rate;

    int err = avcodec_open2(ctx.get(), codec, nullptr);
    if (err < 0) {
      log_av_error(codec_name, "avcodec_open2", err);
      return false;
    }

    // AC3 is fixed at 1536 samples per frame; we already forced
    // packetDuration=32ms in rtsp::cmd_announce so capture frame_size matches.
    const int frame_size = ctx->frame_size > 0 ? ctx->frame_size : 1536;
    const int capture_frame_size = config.packetDuration * stream.sampleRate / 1000;
    if (capture_frame_size != frame_size) {
      BOOST_LOG(error) << codec_name << " encoder expects "sv << frame_size
                       << " samples/frame but capture is "sv << capture_frame_size
                       << "; audio stream will be stopped."sv;
      return false;
    }

    avframe_t frame { av_frame_alloc() };
    if (!frame) {
      BOOST_LOG(error) << "Failed to allocate AVFrame for "sv << codec_name;
      return false;
    }
    frame->format = AV_SAMPLE_FMT_FLTP;
    frame->nb_samples = frame_size;
    if (av_channel_layout_copy(&frame->ch_layout, &ctx->ch_layout) < 0 ||
        av_frame_get_buffer(frame.get(), 0) < 0) {
      BOOST_LOG(error) << "Failed to allocate AVFrame buffers for "sv << codec_name;
      return false;
    }

    avpacket_t pkt { av_packet_alloc() };
    if (!pkt) {
      BOOST_LOG(error) << "Failed to allocate AVPacket for "sv << codec_name;
      return false;
    }

    BOOST_LOG(info) << codec_name << " initialized: "sv << stream.sampleRate / 1000
                    << " kHz, "sv << stream.channelCount << " channels, "sv
                    << bit_rate / 1000 << " kbps"sv;

    const int channels = stream.channelCount;
    int64_t pts = 0;
    while (auto sample = samples->pop()) {
      // Sunshine capture is interleaved float in speaker_e order
      // (FL,FR,FC,LFE,BL,BR for 5.1) which already matches
      // AV_CHANNEL_LAYOUT_5POINT1 channel order, so no remap needed —
      // just deinterleave into planar.
      if (av_frame_make_writable(frame.get()) < 0) {
        BOOST_LOG(error) << codec_name << " av_frame_make_writable failed"sv;
        packets->stop();
        return true;
      }

      const float *src = sample->data();
      for (int s = 0; s < frame_size; ++s) {
        for (int c = 0; c < channels; ++c) {
          ((float *) frame->data[c])[s] = src[s * channels + c];
        }
      }
      frame->pts = pts;
      pts += frame_size;

      err = avcodec_send_frame(ctx.get(), frame.get());
      if (err < 0) {
        log_av_error(codec_name, "avcodec_send_frame", err);
        packets->stop();
        return true;
      }

      if (!drain_packets(ctx.get(), pkt.get(), packets, channel_data, codec_name)) {
        packets->stop();
        return true;
      }
    }

    // Flush: drain any remaining packets and forward them to the client so
    // the tail of the capture isn't lost.
    err = avcodec_send_frame(ctx.get(), nullptr);
    if (err < 0 && err != AVERROR_EOF) {
      log_av_error(codec_name, "flush avcodec_send_frame", err);
      packets->stop();
      return true;
    }
    if (!drain_packets(ctx.get(), pkt.get(), packets, channel_data, codec_name)) {
      packets->stop();
      return true;
    }
    return true;
  }

  static int
  start_audio_control(audio_ctx_t &ctx);
  static void
  stop_audio_control(audio_ctx_t &);
  static void
  apply_surround_params(opus_stream_config_t &stream, const stream_params_t &params);

  int
  map_stream(int channels, bool quality);

  constexpr auto SAMPLE_RATE = 48000;

  // NOTE: If you adjust the bitrates listed here, make sure to update the
  // corresponding bitrate adjustment logic in rtsp_stream::cmd_announce()
  opus_stream_config_t stream_configs[MAX_STREAM_CONFIG] {
    {
      SAMPLE_RATE,
      2,
      1,
      1,
      platf::speaker::map_stereo,
      96000,
    },
    {
      SAMPLE_RATE,
      2,
      1,
      1,
      platf::speaker::map_stereo,
      512000,
    },
    {
      SAMPLE_RATE,
      6,
      4,
      2,
      platf::speaker::map_surround51,
      256000,
    },
    {
      SAMPLE_RATE,
      6,
      6,
      0,
      platf::speaker::map_surround51,
      1536000,
    },
    {
      SAMPLE_RATE,
      8,
      5,
      3,
      platf::speaker::map_surround71,
      450000,
    },
    {
      SAMPLE_RATE,
      8,
      8,
      0,
      platf::speaker::map_surround71,
      2048000,
    },
    {
      SAMPLE_RATE,
      12,
      8,
      4,
      platf::speaker::map_surround714,
      600000,
    },
    {
      SAMPLE_RATE,
      12,
      12,
      0,
      platf::speaker::map_surround714,
      3072000,
    },
  };

  // Raw LPCM passthrough thread: float [-1,1] -> s16 LE, no encoder
  // involved. packetDuration is forced to 5 ms by the client SDP path.
  static void
  encodePcmThread(sample_queue_t samples,
    const opus_stream_config_t &stream,
    const config_t &config,
    std::uint64_t channel_data) {
    auto packets = mail::man->queue<packet_t>(mail::audio_packets);
    const int frame_samples = config.packetDuration * stream.sampleRate / 1000;
    const int channels = stream.channelCount;
    const int pcm_bytes = frame_samples * channels * static_cast<int>(sizeof(int16_t));

    BOOST_LOG(info) << "PCM_S16 passthrough: "sv << stream.sampleRate / 1000 << " kHz, "sv
                    << channels << " channels, "sv << config.packetDuration << " ms frames ("sv
                    << pcm_bytes << " B/frame, "sv
                    << (frame_samples * 1000 / config.packetDuration * channels * 2 * 8 / 1000) << " kbps)"sv;

    while (auto sample = samples->pop()) {
      buffer_t packet { static_cast<std::size_t>(pcm_bytes) };
      const float *src = sample->data();
      auto *out = packet.begin();
      const int total = frame_samples * channels;
      for (int i = 0; i < total; ++i) {
        float v = src[i];
        if (v > 1.0f)
          v = 1.0f;
        else if (v < -1.0f)
          v = -1.0f;
        write_s16le(out + i * 2, static_cast<int16_t>(v * 32767.0f));
      }
      packets->raise(channel_data, std::move(packet));
    }
  }

  // Opus encoder thread (default audio codec). Bit-exact behaviour as the
  // pre-split implementation; only moved out of the dispatcher.
  static void
  encodeOpusThread(sample_queue_t samples,
    const opus_stream_config_t &stream,
    const config_t &config,
    std::uint64_t channel_data) {
    auto packets = mail::man->queue<packet_t>(mail::audio_packets);

    opus_t opus { opus_multistream_encoder_create(
      stream.sampleRate,
      stream.channelCount,
      stream.streams,
      stream.coupledStreams,
      stream.mapping,
      OPUS_APPLICATION_RESTRICTED_LOWDELAY,
      nullptr) };

    opus_multistream_encoder_ctl(opus.get(), OPUS_SET_BITRATE(stream.bitrate));
    opus_multistream_encoder_ctl(opus.get(), OPUS_SET_VBR(0));
    opus_multistream_encoder_ctl(opus.get(), OPUS_SET_COMPLEXITY(10));

    // Note: In-band FEC (OPUS_SET_INBAND_FEC) is a SILK-only feature and has no effect
    // in RESTRICTED_LOWDELAY mode (CELT-only). DRED is the CELT equivalent.

#ifdef OPUS_SET_DRED_DURATION_REQUEST  // Opus >= 1.5.0
    // DRED (Deep REDundancy): ML-based redundancy for graceful packet loss recovery
    // Works with CELT mode (RESTRICTED_LOWDELAY). Embeds redundancy in each packet
    // allowing the decoder to recover up to 100ms of lost audio from subsequent packets.
    opus_multistream_encoder_ctl(opus.get(), OPUS_SET_DRED_DURATION(100));
    BOOST_LOG(info) << "Opus DRED enabled: 100ms redundancy"sv;
#endif

    BOOST_LOG(info) << "Opus initialized: "sv << stream.sampleRate / 1000 << " kHz, "sv
                    << stream.channelCount << " channels, "sv
                    << stream.bitrate / 1000 << " kbps (total), LOWDELAY"sv;

    const int frame_size = config.packetDuration * stream.sampleRate / 1000;
    while (auto sample = samples->pop()) {
      buffer_t packet { 1400 };

      int bytes = opus_multistream_encode_float(opus.get(), sample->data(), frame_size, std::begin(packet), packet.size());
      if (bytes < 0) {
        BOOST_LOG(error) << "Couldn't encode audio: "sv << opus_strerror(bytes);
        packets->stop();
        return;
      }

      packet.fake_resize(bytes);
      packets->raise(channel_data, std::move(packet));
    }
  }

  // Dispatcher: pick the right encoder thread based on the negotiated codec.
  // Each per-codec function owns its own packet-queue handle, init logging
  // and error path, so adding a new codec is just a new case below + a new
  // worst-case entry in stream.cpp's audio_payload table.
  void
  encodeThread(sample_queue_t samples, config_t config, std::uint64_t channel_data) {
    platf::adjust_thread_priority(platf::thread_priority_e::high);
    auto stream = stream_configs[map_stream(config.channels, config.flags[config_t::HIGH_QUALITY])];
    if (config.codec == CODEC_OPUS && config.flags[config_t::CUSTOM_SURROUND_PARAMS]) {
      apply_surround_params(stream, config.customStreamParams);
    }

    switch (config.codec) {
      case CODEC_AC3:
      case CODEC_EAC3: {
        // Codec was already negotiated via RTSP cmd_announce, so the client
        // is committed to decoding an AC3/E-AC3 bitstream. If FFmpeg encoder
        // init fails we MUST stop the stream rather than fall back to Opus
        // — feeding Opus bytes to the client's AC3 decoder produces noise.
        if (encodeThreadFFmpeg(std::move(samples), stream, config, channel_data)) {
          return;
        }
        BOOST_LOG(error) << (config.codec == CODEC_AC3 ? "AC3"sv : "E-AC3"sv)
                         << " encoder init failed; stopping audio stream to avoid "
                            "feeding Opus bytes to the client's AC3 decoder."sv;
        mail::man->queue<packet_t>(mail::audio_packets)->stop();
        return;
      }
      case CODEC_PCM_S16:
        encodePcmThread(std::move(samples), stream, config, channel_data);
        return;
      default:
        encodeOpusThread(std::move(samples), stream, config, channel_data);
        return;
    }
  }

  void
  capture(safe::mail_t mail, config_t config, std::uint64_t channel_data) {
    auto shutdown_event = mail->event<bool>(mail::shutdown);
    if (!config::audio.stream) {
      BOOST_LOG(info) << "Audio streaming is disabled in configuration";
      shutdown_event->view();
      return;
    }
    auto stream = stream_configs[map_stream(config.channels, config.flags[config_t::HIGH_QUALITY])];
    if (config.codec == CODEC_OPUS && config.flags[config_t::CUSTOM_SURROUND_PARAMS]) {
      apply_surround_params(stream, config.customStreamParams);
    }

    BOOST_LOG(debug) << "Audio capture: acquiring context reference";
    auto ref = get_audio_ctx_ref();
    if (!ref) {
      BOOST_LOG(error) << "Audio capture: failed to get context reference";
      return;
    }
    BOOST_LOG(debug) << "Audio capture: context reference acquired successfully";

    // No default playback device: the stream goes on without sound and this thread waits for a device (it is not a failure).
    // Capture starts the moment one appears; the stream ending first just ends the wait.
    if (!wait_default_output(*ref.get(), [&shutdown_event]() { return shutdown_event->peek(); })) {
      return;
    }

    auto init_failure_fg = util::fail_guard([&shutdown_event]() {
      BOOST_LOG(error) << "Unable to initialize audio capture. The stream will not have audio."sv;

      // Wait for shutdown to be signalled if we fail init.
      // This allows streaming to continue without audio.
      shutdown_event->view();
    });

    auto &control = ref->control;
    if (!control) {
      BOOST_LOG(error) << "Audio capture: control is null";
      return;
    }

    const auto host_audio_enabled = config.host_audio_enabled;
    auto host_audio = [&]() {
      return host_audio_enabled ? host_audio_enabled->load(std::memory_order_acquire) : config.flags[config_t::HOST_AUDIO];
    };

    // The virtual device a muted stream runs on takes the widest layout it supports, at most the one the client asked for:
    // VB-CABLE has no 7.1.4 and refuses some bit depths, so a 7.1 stream used to end without sound. A narrower capture is
    // widened with silent channels below. Decided once per stream: the default is switched to this device and captured.
    struct muted_route_t {
      std::string *sink;
      int channels;
      const std::uint8_t *mapping;
    };
    std::optional<muted_route_t> muted_route;
    bool muted_route_decided = false;
    auto muted_route_for_stream = [&]() -> const std::optional<muted_route_t> & {
      if (muted_route_decided || !ref->sink.null) return muted_route;
      muted_route_decided = true;
      auto &null = *ref->sink.null;
      auto sink_for = [&null](int channels) -> std::string * {
        switch (channels) {
          case 2:
            return &null.stereo;
          case 6:
            return &null.surround51;
          case 8:
            return &null.surround71;
          case 12:
            return &null.surround714;
          default:
            return nullptr;
        }
      };
      const int channels = audio_sink_plan::pick_layout(stream.channelCount, [&](int candidate) {
        auto *name = sink_for(candidate);
        return name && !name->empty() && control->is_sink_format_supported(*name);
      });
      auto *name = sink_for(channels);
      if (!name || name->empty()) return muted_route;
      const std::uint8_t *mapping = stream.mapping;
      switch (channels) {
        case 2:
          mapping = platf::speaker::map_stereo;
          break;
        case 6:
          mapping = platf::speaker::map_surround51;
          break;
        case 8:
          mapping = platf::speaker::map_surround71;
          break;
        default:
          break;
      }
      if (channels != stream.channelCount) {
        BOOST_LOG(info) << "Virtual audio sink takes "sv << channels << " channels, capturing those for the "sv << stream.channelCount
                        << "-channel stream with silent extra channels"sv;
      }
      muted_route = muted_route_t { name, channels, channels == stream.channelCount ? stream.mapping : mapping };
      return muted_route;
    };

    // Select and open the capture endpoint when capture starts or the host-playback switch changes,
    // updating the default playback sink whenever the target sink changes.
    auto open_microphone = [&](bool play_on_host, int &capture_channels, const std::uint8_t *&capture_mapping) {
      std::string *sink = &ref->sink.host;
      if (!config::audio.sink.empty()) sink = &config::audio.sink;
      capture_channels = stream.channelCount;
      capture_mapping = stream.mapping;
      if (ref->sink.null && (!play_on_host || sink->empty() || ref->sink.null_is_selected_device)) {
        if (const auto &route = muted_route_for_stream()) {
          sink = route->sink;
          capture_channels = route->channels;
          capture_mapping = route->mapping;
        }
      }
      const auto frame_size = config.packetDuration * stream.sampleRate / 1000;
      const bool continuous_audio = config.flags[config_t::CONTINUOUS_AUDIO];
      const std::string capture_sink = config::audio.sink.empty() ? std::string {} : *sink;
      return control->microphone(capture_mapping, capture_channels, stream.sampleRate, frame_size, continuous_audio, capture_sink);
    };

    auto target_sink_for = [&](bool play_on_host) -> const std::string & {
      if ((!play_on_host || ref->sink.null_is_selected_device) && ref->sink.null) {
        if (const auto &route = muted_route_for_stream()) {
          return *route->sink;
        }
      }
      return ref->sink.host;
    };

    auto apply_host_audio_sink = [&](bool play_on_host) -> bool {
      std::lock_guard lock { ref->sink_mutex };
      return audio_sink_switch::apply_target_sink(
        *control,
        ref->sink.host,
        target_sink_for(play_on_host),
        config::audio.keep_sink_default,
        ref->restore_sink);
    };

    bool applied_host_audio = host_audio();
    if (!ref->sink_flag->exchange(true, std::memory_order_acquire)) {
      if (!apply_host_audio_sink(applied_host_audio)) {
        return;
      }
    }

    int capture_channels = stream.channelCount;
    const std::uint8_t *capture_mapping = stream.mapping;
    auto mic = open_microphone(applied_host_audio, capture_channels, capture_mapping);

    // Opens the capture endpoint again until it works or the stream ends. The system losing its default playback device while
    // streaming waits for a new one (one line in the log); any other failure is tried again every 5 seconds.
    // Nothing is opened while there is no default device (the open would only repeat its own error every second), and the host-playback
    // switch is read again before every attempt: a change made while this waits applies as soon as the capture opens.
    audio_default_wait::once_per_session_t said_once;
    auto reopen_microphone = [&](bool &applied) -> std::unique_ptr<platf::mic_t> {
      auto waiting_fg = util::fail_guard([&]() { ref->capture_waiting_for_device.store(false); });
      while (!shutdown_event->peek()) {
        if (control->default_output_missing()) {
          if (said_once.first(audio_default_wait::reason::no_default)) {
            BOOST_LOG(warning) << "The default playback device is gone; the stream goes on without sound until one is available again"sv;
          }
          ref->capture_waiting_for_device.store(true);
          control->wait_for_default_output(1s);
          continue;
        }
        const bool desired = host_audio();
        if (desired != applied) {
          if (target_sink_for(desired) != target_sink_for(applied) && !apply_host_audio_sink(desired)) {
            BOOST_LOG(error) << "Audio capture: failed to switch audio sink for host_audio change"sv;
            return nullptr;
          }
          applied = desired;
        }
        auto reopened = open_microphone(applied, capture_channels, capture_mapping);
        if (reopened) {
          return reopened;
        }
        BOOST_LOG(warning) << "Couldn't re-initialize audio input"sv;
        shutdown_event->view(5s);
      }
      return nullptr;
    };
    if (!mic && control->default_output_missing()) {
      // the device went away between the wait and the first open: wait for it again
      mic = reopen_microphone(applied_host_audio);
      if (!mic) {
        return;  // the stream ended while waiting
      }
    }
    if (!mic) {
      BOOST_LOG(error) << "Audio capture: failed to initialize microphone";
      return;
    }

    // Audio is initialized, so we don't want to print the failure message
    init_failure_fg.disable();
    BOOST_LOG(info) << "Audio capture initialized successfully, entering sampling loop";

    // Capture takes place on this thread
    platf::adjust_thread_priority(platf::thread_priority_e::critical);

    auto samples = std::make_shared<sample_queue_t::element_type>(30);
    std::thread thread { encodeThread, samples, config, channel_data };

    auto fg = util::fail_guard([&]() {
      samples->stop();
      thread.join();

      shutdown_event->view();
    });

    const int frame_size = config.packetDuration * stream.sampleRate / 1000;

    while (!shutdown_event->peek()) {
      const bool desired_host_audio = host_audio();
      if (desired_host_audio != applied_host_audio) {
        if (target_sink_for(desired_host_audio) != target_sink_for(applied_host_audio)) {
          mic.reset();
          if (!apply_host_audio_sink(desired_host_audio)) {
            BOOST_LOG(error) << "Audio capture: failed to switch audio sink for host_audio change"sv;
            return;
          }
          applied_host_audio = desired_host_audio;
          mic = reopen_microphone(applied_host_audio);
          if (!mic) {
            return;  // only the end of the stream leaves it empty
          }
        }
        else {
          applied_host_audio = desired_host_audio;
        }
      }
      std::vector<float> sample_buffer;
      // the capture layout can change with the host-playback switch: the size follows the current one
      sample_buffer.resize(frame_size * capture_channels);

      auto status = mic->sample(sample_buffer);
      switch (status) {
        case platf::capture_e::ok:
          break;
        case platf::capture_e::timeout:
          continue;
        case platf::capture_e::reinit:
          BOOST_LOG(info) << "Reinitializing audio capture"sv;
          mic.reset();
          mic = reopen_microphone(applied_host_audio);
          if (!mic) {
            return;  // the stream ended while waiting
          }
          continue;
        default:
          return;
      }

      if (capture_channels != stream.channelCount) {
        // 7.1 is the leading part of the 7.1.4 layout, the remaining channels stay zero
        std::vector<float> widened(frame_size * stream.channelCount);
        for (int frame = 0; frame < frame_size; ++frame) {
          std::copy_n(&sample_buffer[frame * capture_channels], capture_channels, &widened[frame * stream.channelCount]);
        }
        sample_buffer = std::move(widened);
      }

      samples->raise(std::move(sample_buffer));
    }

    BOOST_LOG(info) << "Audio capture sampling loop ended (shutdown requested)";
  }

  // 确保唯一实例
  namespace {
    auto control_shared = safe::make_shared<audio_ctx_t>(start_audio_control, stop_audio_control);

    // A control whose original device has not come back yet keeps its restore pending and retries on
    // device notifications, so it outlives the stream that assigned the default. The next stream
    // takes it back unless the last restore finishes first and releases it.
    std::shared_ptr<platf::audio_control_t> parked_control;
    std::mutex parked_control_mutex;

    void
    park_if_pending(audio_ctx_t &ctx) {
      std::lock_guard lock { parked_control_mutex };
      // Recheck under the same lock used by release_restored_control(): the retry
      // may have finished between the first attempt and parking.
      if (ctx.control->has_pending_restore()) {
        // The original device is away and the control restores the default when it returns: it has to
        // outlive the stream, so it is parked here instead of going away with the context.
        parked_control = std::move(ctx.control);
      }
    }
  }  // namespace

  void
  release_restored_control(const platf::audio_control_t *control) {
    std::lock_guard lock { parked_control_mutex };
    if (parked_control.get() == control && !control->has_pending_restore()) {
      parked_control.reset();
    }
  }

  void
  shutdown_audio_control() {
    std::shared_ptr<platf::audio_control_t> control;
    {
      std::lock_guard lock { parked_control_mutex };
      control = std::move(parked_control);
    }
  }

  audio_ctx_ref_t
  get_audio_ctx_ref() {
    return control_shared.ref();
  }

  // 检查音频上下文是否有活动的引用，不触发构造
  bool
  has_audio_ctx_ref() {
    return control_shared.has_ref();
  }

  // 单步原子获取已存在的引用，避免 has_audio_ctx_ref + get_audio_ctx_ref 之间的 TOCTOU
  audio_ctx_ref_t
  try_get_audio_ctx_ref() {
    return control_shared.try_ref();
  }

  bool
  is_audio_ctx_sink_available(const audio_ctx_t &ctx) {
    if (!ctx.control) {
      return false;
    }

    std::string sink;
    {
      std::lock_guard lock { ctx.sink_mutex };
      sink = ctx.sink.host.empty() ? config::audio.sink : ctx.sink.host;
    }
    if (sink.empty()) {
      return false;
    }

    return ctx.control->is_sink_available(sink);
  }

  bool
  wait_default_output(audio_ctx_t &ctx, const std::function<bool()> &stop) {
    if (!ctx.awaiting_default_output.load() || !ctx.control) {
      return true;
    }

    BOOST_LOG(info) << "Audio capture waits for a default playback device; the stream has no sound until then"sv;
    // the sink information (the host sink to restore, the virtual sinks) is read once the device is there
    auto sink = audio_default_wait::wait_for_sink(*ctx.control, stop);
    if (!sink) {
      return false;
    }
    {
      std::lock_guard lock { ctx.sink_mutex };
      if (ctx.awaiting_default_output.load()) {
        ctx.sink = std::move(*sink);
        ctx.awaiting_default_output.store(false);
      }
    }
    BOOST_LOG(info) << "A default playback device is available; audio capture starts"sv;
    return true;
  }

  int
  map_stream(int channels, bool quality) {
    int shift = quality ? 1 : 0;
    switch (channels) {
      case 2:
        return STEREO + shift;
      case 6:
        return SURROUND51 + shift;
      case 8:
        return SURROUND71 + shift;
      case 12:
        return SURROUND714 + shift;
    }
    if (channels >= 12) {
      return SURROUND714 + shift;
    }
    if (channels >= 8) {
      return SURROUND71 + shift;
    }
    return STEREO;
  }

  int
  start_audio_control(audio_ctx_t &ctx) {
    auto fg = util::fail_guard([]() {
      BOOST_LOG(warning) << "There will be no audio"sv;
    });

    ctx.sink_flag = std::make_unique<std::atomic_bool>(false);

    // The default sink has not been replaced yet.
    ctx.restore_sink = false;

    // A control parked by the previous stream still waits for its original device: the new stream
    // takes it back so the restore either completes before the capture starts or is replaced by the
    // new assignment, in one place.
    {
      std::lock_guard parked_lock { parked_control_mutex };
      ctx.control = std::move(parked_control);
    }
    if (!ctx.control && !(ctx.control = platf::audio_control())) {
      return 0;
    }

    auto sink = ctx.control->sink_info();
    if (!sink && !ctx.control->default_output_missing()) {
      // a device may have appeared between the two questions: ask once more before giving up
      sink = ctx.control->sink_info();
    }
    if (!sink) {
      if (ctx.control->default_output_missing()) {
        // A state of the computer, not a fault: no speakers, headphones or virtual output are enabled. The control stays
        // (the microphone redirect needs it); capture waits for a device, see wait_default_output().
        BOOST_LOG(warning) << "The system has no default playback device (no speakers, headphones or virtual speaker is enabled). "
                              "The stream goes on without sound; audio capture starts as soon as a device appears. "
                              "To get sound, plug in speakers or headphones, or enable a virtual one such as VB-CABLE or Steam Streaming Speakers."sv;
        ctx.awaiting_default_output.store(true);
        fg.disable();
        return 0;
      }
      // Failure to start playback must not discard a previous pending restore.
      park_if_pending(ctx);
      // Let the calling code know it failed
      ctx.control.reset();
      return 0;
    }

    ctx.sink = std::move(*sink);

    fg.disable();
    return 0;
  }

  void
  stop_audio_control(audio_ctx_t &ctx) {
    // 检查 control 是否存在，如果不存在则无法恢复 sink
    if (!ctx.control) {
      BOOST_LOG(debug) << "Audio control not available, skipping sink restoration";
      return;
    }

    std::lock_guard lock { ctx.sink_mutex };
    audio_sink_switch::restore_on_stop(
      *ctx.control,
      ctx.sink.host,
      config::audio.sink,
      ctx.restore_sink);
    park_if_pending(ctx);
  }

  void
  apply_surround_params(opus_stream_config_t &stream, const stream_params_t &params) {
    stream.channelCount = params.channelCount;
    stream.streams = params.streams;
    stream.coupledStreams = params.coupledStreams;
    stream.mapping = params.mapping;
  }

  int
  init_mic_redirect_device(std::stop_token stop) {
    // 单步原子获取：仅当音频上下文已存在时使用，绝不重新触发 start_audio_control。
    auto ref = try_get_audio_ctx_ref();
    if (!ref) {
      BOOST_LOG(debug) << "Audio context not active, skipping microphone device initialization";
      return -1;
    }
    if (!ref->control) {
      BOOST_LOG(error) << "Audio context not available for microphone data writing";
      return -1;
    }
    return ref->control->init_mic_redirect_device(stop);
  }

  void
  release_mic_redirect_device() {
    // 单步原子获取：仅当音频上下文已存在时释放设备，避免在已停止后再创建上下文。
    auto ref = try_get_audio_ctx_ref();
    if (!ref) {
      BOOST_LOG(debug) << "Audio context not active, skipping microphone device release";
      return;
    }
    if (!ref->control) {
      BOOST_LOG(warning) << "Audio context not available for microphone device release";
      return;
    }
    ref->control->release_mic_redirect_device();
  }

  int
  write_mic_pcm(const std::int16_t *samples, std::size_t frame_count) {
    // 单步原子获取：避免对已经释放的音频上下文做 check-then-act。
    auto ref = try_get_audio_ctx_ref();
    if (!ref) {
      BOOST_LOG(debug) << "Audio context not active, skipping microphone data write";
      // 注意：这不是错误，而是正常情况
      // 可能音频捕获还没有启动，或者已经停止
      return -1;
    }
    if (!ref->control) {
      BOOST_LOG(warning) << "Audio context reference invalid for microphone data writing";
      return -1;
    }

    return ref->control->write_mic_pcm(samples, frame_count);
  }
}  // namespace audio
