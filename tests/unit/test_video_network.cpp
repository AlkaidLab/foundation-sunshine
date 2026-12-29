#include "src/streaming/fec_shards.h"
#include "src/streaming/video_pacing.h"

#include <cstdio>
#include <gtest/gtest.h>
#include <random>

using namespace std::chrono_literals;

namespace {
  constexpr std::size_t packet_bytes = 1416;
  constexpr auto interval = 16'666'666ns;
  using pacer_t = streaming::video_pacer_t;
  using frame_t = video_fec::frame_t;

  frame_t
  recovery(std::size_t spare) {
    video_fec::controller_t control;
    return control.plan_for_send(849, 20, 2, { 20, spare, true }, 0).value();
  }
}  // namespace

TEST(VideoNetwork, OnlyUnusedSessionBudgetCanPayForAdditionalShards) {
  const auto spare = [](int sent, std::size_t bytes = packet_bytes) {
    return streaming::spare_video_packets(40'000, sent, interval, bytes, 849, 1);
  };
  EXPECT_EQ(spare(40'000), 0u);
  EXPECT_EQ(spare(80'000), 0u);
  EXPECT_EQ(spare(0), 58u);
  EXPECT_EQ(streaming::spare_video_packets(40'000, 0, 0ns, packet_bytes, 849, 1), 0u);
  EXPECT_EQ(streaming::spare_video_packets(40'000, 0, 100ms, packet_bytes, 849, 1), 33u);
  EXPECT_TRUE(recovery(spare(35'000)).skipped);
  EXPECT_EQ(recovery(spare(30'000)).percentage, 1u);
  EXPECT_EQ(recovery(spare(20'800)).percentage, 3u);
  EXPECT_EQ(recovery(spare(20'800, packet_bytes + 32)).percentage, 2u);
}

TEST(VideoNetwork, QueueFlushIsSharedButSocketPressureStaysLocal) {
  const pacer_t::clock::time_point now {};
  streaming::video_send_pressure_t queue, first, other;
  EXPECT_TRUE(queue.busy(now, true, first));
  EXPECT_FALSE(queue.busy(now, false, first));
  first.note(now);
  EXPECT_TRUE(queue.busy(now + 99ms, false, first));
  EXPECT_FALSE(queue.busy(now + 99ms, false, other));
  // A sees the flush and disconnects. B now has the sender to itself.
  queue.note(now + 99ms);
  const auto next = [&](auto time) {
    return recovery(queue.busy(time, false, other) ? 0 : streaming::spare_video_packets(40'000, 20'000, interval, packet_bytes, 849, 1));
  };
  EXPECT_TRUE(next(now + 198ms).skipped);
  EXPECT_EQ(next(now + 199ms).added_parity, 28u);
}

TEST(VideoNetwork, PlannedBlocksEncodeRecoverAndCountExactlyWhatIsSent) {
  const auto frame = recovery(28);
  ASSERT_EQ(frame.count, 4u);
  for (std::size_t prefix : { 0u, 32u }) {
    std::string payload(849 * packet_bytes - 9, ' ');
    std::mt19937 random(1947);
    for (auto &byte : payload) byte = static_cast<char>(random());
    const auto slices = video_fec::slice_blocks(frame, payload, 0, packet_bytes);
    std::size_t bytes = 0;
    for (std::size_t i = 0; i < frame.count; ++i) {
      const auto &block = frame.blocks[i];
      auto shards = stream::fec::encode(block, slices[i], packet_bytes, prefix);
      ASSERT_EQ(shards.data_shards, block.data);
      const auto info = block.fec_info(shards.size() - 1);
      const auto data = info >> 22;
      const auto ratio = (info >> 4) & 0xff;
      ASSERT_EQ(data, block.data);
      ASSERT_EQ(ratio, block.percentage);
      ASSERT_EQ((info >> 12) & 0x3ff, shards.size() - 1);
      ASSERT_EQ(shards.size(), data + (data * ratio + 99) / 100);
      EXPECT_EQ(shards.headers.size(), prefix * shards.size());
      EXPECT_EQ(shards.parity_in(0, block.data), 0u);
      EXPECT_EQ(shards.parity_in(block.data - 2, 5), 3u);
      EXPECT_EQ(shards.parity_in(block.data + 3, block.parity - 3), block.parity - 3);
      for (const auto &buffer : shards.payload_buffers) bytes += buffer.size;
      bytes += shards.headers.size();

      // Lose a full parity budget of data, including the padded last shard.
      std::vector<std::uint8_t> missing(shards.size());
      std::string original;
      for (int j = block.data - block.parity; j < block.data; ++j) {
        missing[j] = 1;
        original.append(shards.data(j), packet_bytes);
        std::memset(shards.data(j), 0, packet_bytes);
      }
      stream::fec::rs_t rs { reed_solomon_new(block.data, block.parity) };
      ASSERT_EQ(reed_solomon_decode(rs.get(), shards.shards_p.begin(), missing.data(), shards.size(), packet_bytes), 0);
      std::string restored;
      for (int j = block.data - block.parity; j < block.data; ++j) restored.append(shards.data(j), packet_bytes);
      EXPECT_EQ(restored, original);
    }
    EXPECT_EQ(bytes, streaming::video_pacing_wire_bytes(frame, packet_bytes + prefix));
    EXPECT_EQ(bytes, 877 * (packet_bytes + prefix));
  }
}

TEST(VideoNetwork, SplitPyrowaveBlockRetainsPositionsWithoutLegacyParity) {
  const auto frame = video_fec::plan(849, 0, 2).value();
  std::string payload(849 * packet_bytes, 'a');
  const auto tail = video_fec::slice_blocks(frame, std::string_view(payload).substr(10 * packet_bytes), 10, packet_bytes);
  auto shards = stream::fec::encode(frame.blocks[0], tail[0], packet_bytes, 32);
  EXPECT_EQ(shards.size() + tail[0].first_shard, frame.blocks[0].data);
  EXPECT_EQ(shards.parity_in(0, shards.size()), 0u);
  EXPECT_THROW(stream::fec::encode(recovery(28).blocks[0], tail[0], packet_bytes, 32), std::invalid_argument);
}

namespace {
  // Erasure model. Include parity in both loss processes and require every
  // block to recover. Compare integer PRNG draws to avoid library-specific
  // binomial distributions changing the sample across platforms.
  int
  random_recoveries(const frame_t &frame) {
    std::mt19937 random(1947);
    int successes = 0;
    for (int trial = 0; trial < 20'000; ++trial) {
      bool ok = true;
      for (const auto &block : frame.blocks) {
        int lost = 0;
        for (int j = 0; j < block.data + block.parity; ++j) lost += random() < 42'949'673u;  // 1%
        ok &= lost <= block.parity;
      }
      successes += ok;
    }
    std::printf("%u%% FEC, 1%% loss: %d/20000 recovered\n", frame.percentage, successes);
    return successes;
  }

  int
  burst_recoveries(const frame_t &frame) {
    const int packets = static_cast<int>(streaming::video_pacing_wire_bytes(frame, 1));
    int successes = 0;
    for (int start = 0; start + 16 <= packets; ++start) {
      bool ok = true;
      int first = 0;
      for (const auto &block : frame.blocks) {
        const int end = first + block.data + block.parity;
        ok &= std::min(end, start + 16) - std::max(first, start) <= block.parity;
        first = end;
      }
      successes += ok;
    }
    return successes;
  }
}  // namespace

TEST(VideoNetwork, IndependentLossAndSixteenPacketBurstsNeedDifferentProtection) {
  const auto none = recovery(0);
  const auto light = recovery(28);
  const auto strong = video_fec::plan(849, 19, 2).value();
  EXPECT_LT(random_recoveries(none), 20);
  EXPECT_GT(random_recoveries(light), 19'700);
  EXPECT_EQ(random_recoveries(strong), 20'000);
  EXPECT_EQ(burst_recoveries(none), 0);
  EXPECT_EQ(burst_recoveries(light), 0);
  EXPECT_EQ(burst_recoveries(strong), 1013 - 15);
  video_fec::controller_t control;
  ASSERT_TRUE(control.report(1, 1000, 50, 0));
  const auto limited = control.plan_for_send(849, 20, 2, { 20, 69, true }, 0).value();
  EXPECT_EQ(limited.percentage, 8u);
  EXPECT_EQ(burst_recoveries(limited), 849 + 18 + 3 * 17 - 15);
}

namespace {
  enum class schedule { half, small_batches, extended, production };
  struct simulation_t {
    int lost = 0;
    bool recovered = true;
    bool following_recovered = true;
    std::chrono::nanoseconds next_wait {};
  };

  // One empty tail-drop queue. Submit a batch atomically, draining
  // continuously at the stated link rate. A following ordinary frame may
  // become ready at any time on the shared broadcast thread.
  simulation_t
  simulate(const frame_t &layout, int mbps, schedule policy, std::chrono::nanoseconds next = interval,
    unsigned sessions = 1, int kib = 256, std::size_t following_data = 60) {
    const pacer_t::clock::time_point start {};
    pacer_t pacer(start);
    const auto wire = streaming::video_pacing_wire_bytes(layout, packet_bytes);
    const bool spread = policy == schedule::production && streaming::should_spread_video_idr(true, layout, sessions);
    const auto added = policy == schedule::production ? layout.added_parity * packet_bytes : 0;
    auto frame = pacer.begin_frame(start, next == 0ns, true, 32'000'000, wire, interval, spread, added);
    if (policy == schedule::extended) frame.rate_bps = streaming::video_pacing_frame_rate_bps(32'000'000, wire, interval, interval * 4 / 10);
    const auto batch = policy == schedule::extended || policy == schedule::small_batches ? 8u : 65536 / packet_bytes;
    auto now = start;
    double queue = 0;
    simulation_t result;
    const auto send = [&](const frame_t &plan, pacer_t::frame_t pacing, bool first) {
      bool recovered = true;
      std::size_t sent = 0;
      for (const auto &block : plan.blocks) {
        int lost = 0;
        std::size_t left = block.data + block.parity;
        while (left) {
          const auto count = std::min(left, pacing.batch_size(batch));
          if (first && spread && now >= start + next) pacing.stop_spreading(sent, packet_bytes);
          const auto due = pacing.paced ? std::max(now, pacer.due(pacing, sent, packet_bytes)) : pacing.start;
          queue = std::max(0.0, queue - std::chrono::duration<double>(due - now).count() * mbps * 125'000);
          now = due;
          for (std::size_t i = 0; i < count; ++i) {
            if (queue + packet_bytes <= kib * 1024) queue += packet_bytes;
            else ++lost;
          }
          sent += count;
          left -= count;
        }
        if (first) result.lost += lost;
        recovered &= lost <= block.parity;
      }
      pacer.end_frame(pacing, sent, packet_bytes, now);
      return recovered;
    };
    result.recovered = send(layout, frame, true);
    const auto ordinary = video_fec::plan(following_data, 20, 2).value();
    const auto following = pacer.begin_frame(std::max(now, start + next), false, true, 32'000'000,
      streaming::video_pacing_wire_bytes(ordinary, packet_bytes), interval);
    result.next_wait = std::chrono::duration_cast<std::chrono::nanoseconds>(following.start - (start + next));
    result.following_recovered = send(ordinary, following, false);
    return result;
  }
}  // namespace

TEST(VideoNetwork, StrongerParityCanTurnDeliveryIntoCongestionLoss) {
  const auto strong = video_fec::plan(849, 19, 2).value();
  EXPECT_TRUE(simulate(recovery(0), 1000, schedule::half).recovered);
  EXPECT_TRUE(simulate(recovery(28), 1000, schedule::half).recovered);
  const auto baseline = simulate(strong, 1000, schedule::half);
  EXPECT_EQ(baseline.lost, 120);
  EXPECT_FALSE(baseline.recovered);
  const auto small = simulate(strong, 1000, schedule::small_batches);
  EXPECT_EQ(small.lost, 97);
  EXPECT_FALSE(small.recovered);
  EXPECT_EQ(simulate(strong, 1000, schedule::extended).lost, 0);
  EXPECT_EQ(simulate(strong, 1000, schedule::production).lost, 0);
  EXPECT_EQ(simulate(video_fec::plan(848, 20, 2).value(), 1000, schedule::production).lost, 0);
  EXPECT_TRUE(simulate(recovery(28), 800, schedule::production).recovered);
  EXPECT_FALSE(simulate(strong, 800, schedule::production).recovered);
  for (auto policy : { schedule::half, schedule::extended, schedule::production }) {
    EXPECT_FALSE(simulate(video_fec::plan(300, 20, 2).value(), 100, policy).recovered);
  }
}

TEST(VideoNetwork, SharedSenderKeepsOriginalProtectionWithoutAddingParity) {
  const auto spare = streaming::spare_video_packets(40'000, 20'000, interval, packet_bytes, 849, 2);
  EXPECT_EQ(spare, 0u);
  const auto shared = recovery(spare);
  EXPECT_TRUE(shared.skipped);
  const auto previous = simulate(recovery(28), 950, schedule::half, interval, 2);
  EXPECT_EQ(previous.lost, 23);
  EXPECT_FALSE(previous.recovered);
  for (auto arrival = 100us; arrival <= interval; arrival += 100us) {
    const auto pair = simulate(shared, 950, schedule::production, arrival, 2);
    EXPECT_EQ(pair.lost, 0) << arrival;
    EXPECT_TRUE(pair.following_recovered) << arrival;
    EXPECT_EQ(pair.next_wait, simulate(recovery(0), 950, schedule::half, arrival).next_wait) << arrival;
  }

  video_fec::controller_t control;
  const auto exact = control.plan_for_send(848, 20, 2, { 20, spare, true }, 0).value();
  EXPECT_EQ(exact.percentage, 20u);
  EXPECT_EQ(exact.added_parity, 0u);
  EXPECT_EQ(simulate(exact, 1000, schedule::production, interval, 2).lost, simulate(exact, 1000, schedule::half).lost);
}

TEST(VideoNetwork, YieldingKeepsNextBatchOnTimeWithoutACatchUpBurst) {
  const pacer_t::clock::time_point start {};
  pacer_t pacer(start);
  auto frame = pacer.begin_frame(start, false, true, 32'000'000, 877 * packet_bytes, interval, true, 28 * packet_bytes);
  const auto next = pacer.due(frame, 640, packet_bytes);
  const auto later = pacer.due(frame, 656, packet_bytes);
  frame.stop_spreading(640, packet_bytes);
  EXPECT_FALSE(frame.spread());
  EXPECT_EQ(frame.batch_size(46), 16u);
  EXPECT_EQ(pacer.due(frame, 640, packet_bytes), next);
  EXPECT_GT(pacer.due(frame, 656, packet_bytes), next);
  EXPECT_LT(pacer.due(frame, 656, packet_bytes), later);
  EXPECT_EQ(frame.rate_bps, streaming::video_pacing_frame_rate_bps(32'000'000, 849 * packet_bytes, interval));
}

TEST(VideoNetwork, EarlyArrivalsPreserveDeliveryAndBoundFollowingFrameWait) {
  const auto frame = recovery(streaming::spare_video_packets(40'000, 20'000, interval, packet_bytes, 849, 1));
  ASSERT_EQ(frame.added_parity, 28u);
  EXPECT_FALSE(streaming::should_spread_video_idr(false, frame, 1));
  EXPECT_FALSE(streaming::should_spread_video_idr(true, recovery(0), 1));
  EXPECT_FALSE(streaming::should_spread_video_idr(true, frame, 2));
  EXPECT_FALSE(streaming::should_spread_video_idr(true, video_fec::plan(300, 20, 2).value(), 1));
  EXPECT_EQ(simulate(frame, 1000, schedule::production).next_wait, 0ns);
  EXPECT_EQ(simulate(frame, 1000, schedule::production, 0ns).next_wait, 0ns);
  EXPECT_GT(simulate(frame, 1000, schedule::extended, 9ms).next_wait, 5ms);
  for (auto arrival = 100us; arrival <= interval; arrival += 100us) {
    const auto baseline = simulate(recovery(0), 950, schedule::half, arrival);
    const auto guarded = simulate(frame, 950, schedule::production, arrival);
    ASSERT_EQ(baseline.lost, 0) << arrival;
    ASSERT_TRUE(baseline.following_recovered) << arrival;
    EXPECT_EQ(guarded.lost, 0) << arrival;
    EXPECT_TRUE(guarded.following_recovered) << arrival;
    EXPECT_TRUE(simulate(frame, 950, schedule::production, arrival, 1, 256, 100).following_recovered) << arrival;
    EXPECT_LE(guarded.next_wait, baseline.next_wait + streaming::video_pacing_extension(interval)) << arrival;
    EXPECT_EQ(simulate(frame, 1200, schedule::production, arrival, 1, 64).lost, 0) << arrival;
  }
}

TEST(VideoNetwork, PacingExtensionRespectsThresholdTransportAndDebt) {
  const pacer_t::clock::time_point start {};
  pacer_t pacer(start);
  const auto wire = 877 * packet_bytes;
  EXPECT_FALSE(pacer.begin_frame(start, false, false, 32'000'000, wire, interval, true).spread());
  EXPECT_FALSE(pacer.begin_frame(start, true, true, 32'000'000, wire, interval, true).spread());
  const auto frame = pacer.begin_frame(start, false, true, 32'000'000, wire, 100ms, true);
  EXPECT_EQ(frame.batch_size(46), 16u);
  EXPECT_EQ(frame.batch_size(4), 4u);
  EXPECT_LE(pacer.due(frame, 877, packet_bytes), start + 52ms + 1us);
  pacer.end_frame(frame, 877, packet_bytes, start + 51ms);
  EXPECT_LE(pacer.next_frame_start(), start + 51ms);
  const auto regular = pacer.begin_frame(start + 100ms, false, true, 32'000'000, wire, interval);
  pacer.end_frame(regular, 877, packet_bytes, start + 108ms);
  EXPECT_FALSE(pacer.begin_frame(start + 108ms, false, true, 32'000'000, wire, interval, true).spread());
}
