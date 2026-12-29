/**
 * @file src/streaming/video_pacing.h
 * @brief Rate selection and packet time slots for large video frames.
 *
 * Pacing exists to keep one frame from leaving as a single line-rate burst
 * (RFC 8085 section 3.1.6, fs-rfc8085-udp-20261112). It must never become a
 * queue of its own: the video thread sends frames one after another, so a
 * frame that takes longer to pace than the frame interval delays every frame
 * behind it, and a full packet queue is cleared as a whole (safe::queue_t).
 * WebRTC's pacer keeps the same two guards: the pacing rate is the media rate
 * times a multiplier above one, and a queue that grows past its time limit is
 * drained at the rate that meets the limit (fs-webrtc-pacing-controller-h-20261115,
 * fs-webrtc-pacing-controller-cc-20261115, fs-webrtc-goog-cc-20261115).
 * Here the limit is a share of the frame interval, because a game stream has
 * no use for a frame that arrives later than the next one.
 */
#pragma once

#include "fec.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace streaming {

  constexpr std::uint64_t video_pacing_headroom_percent = 80;

  /// Normal pacing budget, before the bounded extension for an isolated IDR.
  constexpr std::uint64_t video_pacing_frame_share_percent = 50;

  // The broadcast thread owns this state. A socket rejection or queue
  // flush suppresses extra work for one send meter bucket, even after the
  // queue has drained. Leave existing protection and pacing intact.
  class video_send_pressure_t {
  public:
    using clock = std::chrono::steady_clock;

    void
    note(clock::time_point now) noexcept {
      until_ = now + std::chrono::milliseconds(100);
    }

    bool
    busy(clock::time_point now, bool waiting, const video_send_pressure_t &socket) const noexcept {
      return waiting || now < until_ || now < socket.until_;
    }

  private:
    clock::time_point until_ {};
  };

  inline std::chrono::nanoseconds
  video_pacing_extension(std::chrono::nanoseconds interval) noexcept {
    return std::min<std::chrono::nanoseconds>(interval / 10, std::chrono::milliseconds(2));
  }

  // Allow at most one frame interval of unused session budget for parity
  // that used to be skipped. Recent socket output (including audio) only
  // consumes this budget. Neither value measures available path capacity.
  inline std::size_t
  spare_video_packets(int total_kbps, int sent_kbps, std::chrono::nanoseconds interval, std::size_t packet_bytes,
    std::size_t data_packets, unsigned sessions) noexcept {
    if (sessions != 1 || data_packets > video_fec::max_data_shards_per_frame ||
        sent_kbps < 0 || total_kbps <= sent_kbps || interval.count() <= 0 || !packet_bytes) return 0;
    const auto ns = std::min<std::int64_t>(interval.count(), 1'000'000'000);
    const auto spare = static_cast<std::uint64_t>(total_kbps - sent_kbps) * ns / 8'000'000 / packet_bytes;
    // Even if the next frame arrives early, the sender must be able to
    // serialize all committed parity at the original data-only pacing rate.
    const auto extra_ns = static_cast<std::uint64_t>(video_pacing_extension(interval).count());
    const auto slots = data_packets * extra_ns * 100 / video_pacing_frame_share_percent / interval.count();
    return std::min<std::uint64_t>(spare, slots);
  }

  inline bool
  should_spread_video_idr(bool idr, const video_fec::frame_t &layout, unsigned sessions) noexcept {
    return idr && layout.percentage && layout.count == video_fec::max_blocks && sessions == 1;
  }

  // Accelerating an IDR with newly committed repair packets can drop the
  // reference its successor needs. Keep the existing bounded window for
  // one dependent frame only. Recheck before every batch so a backlog,
  // queue flush, recovery request or second stream still takes priority.
  template <class Queue>
  bool
  should_yield_video_idr(Queue &packets, std::uint64_t channel, std::uint64_t seen_clears, unsigned sessions, bool added_parity) {
    if (sessions != 1) return true;
    return packets.peek_if([&](const auto &next, std::size_t depth, std::uint64_t clears) {
      return !added_parity || depth != 1 || clears != seen_clears || !next || next->channel_data != channel ||
             next->is_idr() || next->after_ref_frame_invalidation || next->pyrowave_prefix;
    });
  }

  /**
   * @brief The sustained pacing rate: what a frame of ordinary size is paced at.
   *
   * Keep up with recent output above the encoder budget to avoid building
   * a local queue. The meter counts submissions, including parity and audio.
   * It cannot tell how much the receiver or the path can handle.
   */
  inline std::uint64_t
  video_pacing_rate_bps(int measured_kbps, int configured_kbps) noexcept {
    if (measured_kbps > configured_kbps && measured_kbps > 0) {
      return static_cast<std::uint64_t>(measured_kbps) * 1000;
    }
    if (configured_kbps <= 0) return 0;
    return static_cast<std::uint64_t>(configured_kbps) * 1000 * video_pacing_headroom_percent / 100;
  }

  /**
   * @brief The rate one frame is paced at: the sustained rate, raised so the frame fits its share of the frame interval.
   *
   * Without the raise, a frame at the average size needs 1 / headroom of the frame interval and a larger one more, so
   * the pacer falls behind the capture clock exactly when the picture changes most.
   *
   * @param sustained_bps The rate from video_pacing_rate_bps().
   * @param wire_bytes The bytes this frame puts on the wire, parity included.
   * @param frame_interval The capture interval of the stream.
   * @param extra Additional time for an isolated key frame.
   * @return 0 when the frame cannot be paced (no sustained rate or no interval).
   */
  inline std::uint64_t
  video_pacing_frame_rate_bps(std::uint64_t sustained_bps, std::size_t wire_bytes, std::chrono::nanoseconds frame_interval,
    std::chrono::nanoseconds extra = {}) noexcept {
    if (sustained_bps == 0 || frame_interval.count() <= 0) return 0;
    const auto budget_ns = frame_interval.count() * (video_pacing_frame_share_percent / 100.0L) + extra.count();
    const auto budget_seconds = budget_ns * 1e-9L;
    const auto needed = static_cast<long double>(wire_bytes) * 8.0L / budget_seconds;
    return std::max(sustained_bps, static_cast<std::uint64_t>(needed + 0.5L));
  }

  /// The frame rates a client may ask for while a stream runs (control message and HTTP API).
  inline constexpr double dynamic_fps_min = 1.0;
  inline constexpr double dynamic_fps_max = 1000.0;

  /// True for a finite frame rate inside [dynamic_fps_min, dynamic_fps_max]; NaN and infinity are out.
  inline bool
  dynamic_fps_in_range(double frames_per_second) noexcept {
    return frames_per_second >= dynamic_fps_min && frames_per_second <= dynamic_fps_max;
  }

  /// The capture interval of a stream at the given frame rate; zero when the rate is unusable, which disables pacing.
  inline std::chrono::nanoseconds
  video_frame_interval(double frames_per_second) noexcept {
    if (!(frames_per_second > 0.0)) return {};
    const double interval_ns = 1e9 / frames_per_second;
    // A rate so small that the interval no longer fits the counter would be undefined behaviour in the conversion.
    if (!(interval_ns < 9.0e18)) return {};
    return std::chrono::nanoseconds { static_cast<std::int64_t>(interval_ns) };
  }

  /**
   * @brief The bytes a frame puts on the wire, from its planned FEC layout (video_fec::frame_t).
   *
   * The layout is the source of truth: a client's minimum parity packet count can plan far more parity than the
   * configured percentage, and every shard is a full packet.
   */
  template <class Layout>
  inline std::size_t
  video_pacing_wire_bytes(const Layout &layout, std::size_t packet_bytes) noexcept {
    std::size_t packets = 0;
    for (std::size_t index = 0; index < layout.count; ++index) {
      packets += static_cast<std::size_t>(layout.blocks[index].data) + static_cast<std::size_t>(layout.blocks[index].parity);
    }
    return packets * packet_bytes;
  }

  inline bool
  should_pace_video_frame(bool key_frame, std::size_t frame_bytes, std::size_t burst_budget_bytes) noexcept {
    (void) key_frame;
    return burst_budget_bytes != 0 && frame_bytes >= burst_budget_bytes;
  }

  // fs-rfc8085-udp-20261112 section 3.1.6 recommends regulating UDP bursts. A slot is the
  // elapsed time at which packet_index may be submitted at rate_bps.
  //
  // The result is floor(packet_index * packet_bytes * 8e9 / rate_bps) in whole nanoseconds, computed in integers so
  // the value is exact and the same on every compiler. It used to go through long double, which on x86 means x87:
  // Clang switches the x87 rounding mode around every float-to-integer conversion, and that made this function
  // 3x slower than under GCC. Every frame a stream sends (well under 2 GB on the wire) takes one 64-bit multiply and
  // one 64-bit divide; a divide estimated through a double was slower than the divide itself on a 13th-generation Core
  // under both compilers, and Clang's build of it was 40% slower than GCC's. Larger inputs use 128-bit integers where
  // the compiler has them, and the result saturates at the largest nanosecond count instead of wrapping.
  inline std::chrono::nanoseconds
  video_packet_slot(std::size_t packet_index, std::size_t packet_bytes, std::uint64_t rate_bps) noexcept {
    if (rate_bps == 0 || packet_bytes == 0 || packet_index == 0) return {};
    constexpr std::uint64_t ns_per_byte_second = 8ull * 1'000'000'000ull;
    constexpr auto max_ns = static_cast<std::uint64_t>(INT64_MAX);
#if defined(__SIZEOF_INT128__) && !defined(SUNSHINE_VIDEO_PACING_NO_INT128)
    const auto bytes = static_cast<unsigned __int128>(packet_index) * packet_bytes;
    if (bytes <= UINT64_MAX / ns_per_byte_second) {
      return std::chrono::nanoseconds { static_cast<std::int64_t>(std::min(static_cast<std::uint64_t>(bytes) * ns_per_byte_second / rate_bps, max_ns)) };
    }
    // floor((q * rate + r) * k / rate) = q * k + floor(r * k / rate), with r < rate <= 2^64 so r * k fits in 128 bits.
    const auto whole = bytes / rate_bps;
    const auto rest = bytes % rate_bps;
    if (whole > max_ns / ns_per_byte_second) return std::chrono::nanoseconds { INT64_MAX };
    const auto ns = static_cast<std::uint64_t>(whole) * ns_per_byte_second + static_cast<std::uint64_t>(rest * ns_per_byte_second / rate_bps);
    return std::chrono::nanoseconds { static_cast<std::int64_t>(std::min(ns, max_ns)) };
#else
    // No 128-bit integer (32-bit targets, MSVC). The 64-bit path is exact while the product below fits in 64 bits,
    // which holds for every frame a stream sends; beyond it a double is accurate to far under a nanosecond per slot.
    if (static_cast<std::uint64_t>(packet_index) <= UINT64_MAX / ns_per_byte_second / packet_bytes) {
      const auto ns = static_cast<std::uint64_t>(packet_index) * packet_bytes * ns_per_byte_second / rate_bps;
      return std::chrono::nanoseconds { static_cast<std::int64_t>(std::min(ns, max_ns)) };
    }
    const double ns = static_cast<double>(packet_index) * static_cast<double>(packet_bytes) * 8e9 / static_cast<double>(rate_bps);
    return std::chrono::nanoseconds { ns >= 9.2e18 ? INT64_MAX : static_cast<std::int64_t>(ns) };
#endif
  }

  /**
   * @brief The schedule of the video send thread: where each paced frame starts and when each batch is due.
   *
   * A frame is paced when it is large enough or immediately follows an extended IDR in the same stream. A
   * waiting frame disables pacing within the current frame. Scheduled debt is capped at one frame interval.
   * Separately, even an unpaced frame must respect the last batch of an extended IDR. If submission runs
   * late, only one batch at the regular rate can remain outstanding from the actual submission time.
   */
  class video_pacer_t {
  public:
    using clock = std::chrono::steady_clock;

    struct frame_t {
      bool paced = false;
      clock::time_point start {};
      std::uint64_t rate_bps = 0;
      std::chrono::nanoseconds interval {};
      std::uint64_t regular_rate_bps = 0;
      std::chrono::nanoseconds offset {};
      bool small_batches = false;
      bool follows_idr = false;
      bool extended_idr = false;
      std::optional<std::uint32_t> extended_session;
      clock::time_point submitted_until {};

      // Overdue batches can be submitted back to back. A rejected or
      // shorter batch must not erase an earlier batch's remaining slot.
      void
      note_submission(std::size_t accepted, std::size_t packet_bytes, clock::time_point now) noexcept {
        if (!extended_idr || !accepted) return;
        const auto end = now + video_packet_slot(accepted, packet_bytes, regular_rate_bps);
        submitted_until = std::max(submitted_until, end);
      }

      bool
      spread() const noexcept {
        return regular_rate_bps > rate_bps;
      }

      void
      stop_spreading(std::size_t sent, std::size_t packet_bytes) noexcept {
        // Change the slope at the next slot, not at the start of the frame.
        // Otherwise every slot borrowed so far becomes due in one burst.
        if (!spread()) return;
        offset = video_packet_slot(sent, packet_bytes, rate_bps) - video_packet_slot(sent, packet_bytes, regular_rate_bps);
        rate_bps = regular_rate_bps;
      }

      std::size_t
      batch_size(std::size_t transport_limit, std::size_t sent) const noexcept {
        // Split only the first transport batch. Keep all later slots,
        // including the last batch of a normally paced frame, unchanged.
        if (follows_idr && sent < transport_limit) return std::min<std::size_t>(8, transport_limit - sent);
        return small_batches ? std::min<std::size_t>(16, transport_limit) : transport_limit;
      }
    };

    explicit video_pacer_t(clock::time_point now = clock::now()):
        next_frame_start_ { now } {}

    frame_t
    begin_frame(
      clock::time_point now,
      bool frame_waiting,
      bool large_enough,
      std::uint64_t sustained_bps,
      std::size_t wire_bytes,
      std::chrono::nanoseconds frame_interval,
      bool isolated_large_idr = false,
      std::size_t added_parity_bytes = 0,
      std::optional<std::uint32_t> isolated_session = std::nullopt) const noexcept {
      frame_t frame;
      frame.start = std::max(now, idr_batch_end_);
      frame.interval = frame_interval;
      // Only the immediate successor can share the IDR's tail. Even a frame
      // below the normal threshold can otherwise arrive as one large burst.
      const auto extra = video_pacing_extension(frame_interval);
      frame.follows_idr = sustained_bps && !frame_waiting && !isolated_large_idr && isolated_session &&
                          isolated_session == previous_idr_session_ && now < idr_batch_end_ + extra / 2;
      // A sub-threshold frame gets half the extra window (at most 1 ms),
      // never the half-frame budget used by a regular large frame.
      const auto interval = frame.follows_idr && !large_enough ? extra : frame_interval;
      frame.rate_bps = video_pacing_frame_rate_bps(sustained_bps, wire_bytes - added_parity_bytes, interval);
      frame.regular_rate_bps = frame.rate_bps;
      frame.paced = (large_enough || frame.follows_idr) && !frame_waiting && frame.rate_bps != 0;
      if (frame.paced) frame.start = std::max(next_frame_start_, frame.start);
      // Only borrow time when the shared sender is caught up. Leave at
      // least 40% of the interval free, and add at most 2 ms at low FPS.
      if (isolated_large_idr && frame.paced && frame.start == now) {
        frame.rate_bps = video_pacing_frame_rate_bps(sustained_bps, wire_bytes, frame_interval, extra);
        frame.extended_idr = frame.spread();
        if (frame.extended_idr) frame.extended_session = isolated_session;
      }
      frame.small_batches = frame.paced && (frame.spread() || added_parity_bytes != 0);
      return frame;
    }

    /// The time batch number packets_sent (counted in packets already submitted) may go out.
    [[nodiscard]] clock::time_point
    due(const frame_t &frame, std::size_t packets_sent, std::size_t packet_bytes) const noexcept {
      if (!frame.paced) return frame.start;
      return frame.start + frame.offset + video_packet_slot(packets_sent, packet_bytes, frame.rate_bps);
    }

    void
    end_frame(const frame_t &frame, std::size_t packets_sent, std::size_t packet_bytes, clock::time_point now) noexcept {
      idr_batch_end_ = frame.submitted_until;
      previous_idr_session_ = idr_batch_end_ == clock::time_point {} ? std::nullopt : frame.extended_session;
      if (!frame.paced) {
        next_frame_start_ = now;
        return;
      }
      const auto scheduled = frame.extended_idr ? idr_batch_end_ : due(frame, packets_sent, packet_bytes);
      next_frame_start_ = std::min(scheduled, frame.start + frame.interval);
    }

    [[nodiscard]] clock::time_point
    next_frame_start() const noexcept {
      return std::max(next_frame_start_, idr_batch_end_);
    }

  private:
    clock::time_point next_frame_start_;
    clock::time_point idr_batch_end_ {};
    std::optional<std::uint32_t> previous_idr_session_;
  };

}  // namespace streaming
