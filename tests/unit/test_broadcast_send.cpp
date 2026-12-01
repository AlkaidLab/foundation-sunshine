#include "src/streaming/broadcast_send.h"
#include "src/streaming/video_ccfb.h"

#include <array>
#include <chrono>
#include <future>
#include <vector>

#include <boost/asio/ip/address.hpp>
#include <gtest/gtest.h>

using namespace std::chrono_literals;

TEST(BroadcastSessions, RemovingSessionDoesNotWaitForInFlightSnapshot) {
  streaming::live_broadcast_sessions_t<int> sessions;
  auto session = std::make_shared<int>(42);
  const auto old_id = sessions.add(session);
  auto snapshot = sessions.snapshot(old_id);
  ASSERT_EQ(snapshot, session);
  session.reset();

  auto removed = std::async(std::launch::async, [&] { sessions.remove(old_id); });
  const auto removed_while_snapshot_held = removed.wait_for(2s);
  EXPECT_EQ(removed_while_snapshot_held, std::future_status::ready);
  EXPECT_EQ(*snapshot, 42);
  snapshot.reset();
  removed.get();

  auto new_session = std::make_shared<int>(43);
  const auto new_id = sessions.add(new_session);
  EXPECT_NE(new_id, old_id);
  EXPECT_FALSE(sessions.snapshot(old_id));
  EXPECT_EQ(sessions.snapshot(new_id), new_session);
}

namespace {
  struct batch_fixture_t {
    std::array<char, 5> headers {};
    std::array<char, 10> payload {};
    std::vector<platf::buffer_descriptor_t> buffers { { payload.data(), 4 }, { payload.data() + 4, 6 } };
    boost::asio::ip::address peer, source;
    platf::batched_send_info_t batch { headers.data(), 1, buffers, 2, 1, 4, 0, peer, 47998, source };
  };
}  // namespace

TEST(BroadcastSend, BatchWouldBlockDropsWithoutFallback) {
  batch_fixture_t f;
  const auto result = streaming::submit_video_batch(f.batch, [] { return true; }, [](auto &batch) {
    batch.would_block = true;
    return false; }, [](auto &) {
    ADD_FAILURE() << "A congested socket must not receive a fallback send";
    return false; });

  EXPECT_EQ(result.sent, 0u);
  EXPECT_EQ(result.dropped_for_backpressure, 4u);
}

TEST(BroadcastSend, FallbackAccountsForAcceptedPacketsAndDropsBlockedTail) {
  batch_fixture_t f;
  std::size_t calls = 0;
  const auto result = streaming::submit_video_batch(f.batch, [] { return true; }, [](auto &) { return false; }, [&](auto &packet) {
      ++calls;
      EXPECT_EQ(packet.header, f.headers.data() + calls);
      EXPECT_EQ(packet.payload, f.payload.data() + 2 * calls);
      EXPECT_EQ(packet.target_port, f.batch.target_port);
      packet.would_block = calls == 2;
      return !packet.would_block; });

  EXPECT_EQ(calls, 2u);
  EXPECT_EQ(result.sent, 1u);
  EXPECT_EQ(result.dropped_for_backpressure, 3u);
}

TEST(BroadcastSend, MatDataAndParityBackpressureCountDropsWithoutLatchingFailure) {
  int accepted = 0;
  int dropped = 0;
  bool mat_send_failed = false;
  const auto account = [&](bool sent, bool would_block) {
    streaming::account_audio_datagram(
      sent, would_block, [&] { ++accepted; }, [&] { ++dropped; }, [&] { mat_send_failed = true; });
  };

  account(false, true);  // data datagram
  account(false, true);  // parity datagram
  EXPECT_EQ(dropped, 2);
  EXPECT_EQ(accepted, 0);
  EXPECT_FALSE(mat_send_failed);

  account(true, false);
  EXPECT_EQ(accepted, 1);
  EXPECT_FALSE(mat_send_failed);

  account(false, false);
  EXPECT_TRUE(mat_send_failed);
  EXPECT_EQ(dropped, 2);
}

TEST(BroadcastSend, StopDuringFallbackPreventsFurtherSends) {
  batch_fixture_t f;
  bool active = true;
  const auto result = streaming::submit_video_batch(f.batch, [&] { return active; }, [](auto &) { return false; }, [&](auto &) {
      EXPECT_TRUE(active);
      active = false;
      return true; });

  EXPECT_EQ(result.sent, 1u);
  EXPECT_EQ(result.dropped_for_backpressure, 0u);
}

TEST(BroadcastSend, RecordsExactSubmittedRangeOnPartialFallback) {
  batch_fixture_t f;
  std::vector<std::size_t> recorded;
  unsigned calls = 0;
  streaming::submit_video_batch(f.batch, [] { return true; }, [](auto &) { return false; }, [&](auto &) { return ++calls != 2; }, [&](auto offset, auto count) {
      EXPECT_EQ(count, 1u);
      recorded.push_back(offset); });
  EXPECT_EQ(recorded, (std::vector<std::size_t> { f.batch.block_offset, f.batch.block_offset + 2, f.batch.block_offset + 3 }));
}

TEST(VideoCcfb, MatchesWrappedReportsAndKeepsMissingSeparateFromUnknown) {
  auto host = std::make_unique<streaming::video_ccfb_t>();
  auto now = streaming::video_ccfb_t::clock::time_point {} + 1s;
  host->prepare(65534, 3, 17, true, 65536);
  host->submitted(65534, 2, now);
  host->submitted(65536, 1, now + 2ms);
  host->finish(17);
  // Independent wire fixture with a covered hole and an unseen packet.
  std::array<std::uint8_t, 24> report { 0x8b, 205, 0, 5, 0, 0, 0, 1, 0, 0, 0, 0, 0xff, 0xfe, 0, 2, 0x80, 0, 0, 0, 0xff, 0xff, 0xff, 0xc0 };
  auto send = [&](auto when) {
    return host->feedback({ reinterpret_cast<const char *>(report.data()), report.size() }, when);
  };
  auto stats = send(now);
  ASSERT_TRUE(stats);
  EXPECT_EQ(stats->sent, 3u);
  EXPECT_EQ(stats->covered, 2u);
  EXPECT_EQ(stats->received, 1u);
  EXPECT_FALSE(stats->peak_idr);
  report[13] = 0xff;
  ccfbPut32(report.data() + 20, 128);
  ccfbPut16(report.data() + 16, 0xe002);
  ccfbPut16(report.data() + 18, 0x8000);
  send(now + 1s);
  stats = send(now + 5s);
  ASSERT_TRUE(stats && stats->peak_idr);
  EXPECT_EQ(stats->covered, 3u);
  EXPECT_EQ(stats->received, 3u);
  EXPECT_EQ(stats->ce, 1u);
  EXPECT_EQ(stats->parity_received, 1u);
  EXPECT_EQ(stats->all_shards_timed_frames, 1u);
  EXPECT_DOUBLE_EQ(stats->peak_idr->tx_ms, 2.0);
  EXPECT_DOUBLE_EQ(stats->peak_idr->rx_ms, 192 * 1000.0 / 65536);
  report[11] = 1;  // another media SSRC
  EXPECT_FALSE(send(now + 10s));
}

TEST(VideoCcfb, FeedbackRacingSubmissionOnlyCountsAcceptedPackets) {
  auto host = std::make_unique<streaming::video_ccfb_t>();
  auto now = streaming::video_ccfb_t::clock::time_point {} + 1s;
  host->prepare(0, 2, 0, false, 2);
  std::array<std::uint8_t, 24> report { 0x8b, 205, 0, 5, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 2, 0xe0, 0, 0xe0, 0, 0, 0, 0, 0 };
  std::string_view wire { reinterpret_cast<const char *>(report.data()), report.size() };
  auto stats = host->feedback(wire, now);
  ASSERT_TRUE(stats);
  EXPECT_EQ(stats->received, 0u);
  host->submitted(1, 1, now);
  host->finish(0);
  stats = host->feedback(wire, now + 5s);
  ASSERT_TRUE(stats);
  EXPECT_EQ(stats->sent, 1u);
  EXPECT_EQ(stats->received, 1u);
  EXPECT_EQ(stats->ce, 1u);
  EXPECT_EQ(stats->all_shards_timed_frames, 1u);
}

TEST(BroadcastSend, ResumesAfterKernelAcceptedPrefix) {
  batch_fixture_t f;
  std::vector<std::size_t> offsets;
  auto result = streaming::submit_video_batch(f.batch, [] { return true; }, [](auto &batch) { batch.submitted_prefix = 2; return false; }, [](auto &) { return true; }, [&](auto offset, auto) { offsets.push_back(offset); });
  EXPECT_EQ(result.sent, 4u);
  EXPECT_EQ(offsets, (std::vector<std::size_t> { f.batch.block_offset, f.batch.block_offset + 2, f.batch.block_offset + 3 }));
}

TEST(VideoCcfb, ClientReportsCrossMtuAndReorderedFeedbackRepairsCoverage) {
  auto host = std::make_unique<streaming::video_ccfb_t>();
  auto client = std::make_unique<CCFB_RECEIVER>();
  constexpr unsigned packet_count = 600;
  const auto now = streaming::video_ccfb_t::clock::time_point {} + 1s;
  host->prepare(65500, packet_count, 3, true, 66000);
  host->submitted(65500, packet_count, now);
  host->finish(3);
  for (unsigned i = 0; i < packet_count; ++i) {
    ccfbRecord(client.get(), std::uint16_t(65500 + i), 3, 10000 + i * 100, i == 4 ? 3 : 2);
  }
  std::int64_t begin, end;
  ASSERT_TRUE(ccfbTakeRange(client.get(), &begin, &end));
  auto report = [&](std::int64_t from, unsigned count, unsigned time_us) {
    std::array<std::uint8_t, CCFB_MAX_BYTES> buf;
    const auto size = ccfbEncode(client.get(), from, count, time_us, ccfbCompactNtp(time_us), buf.data());
    return std::string(reinterpret_cast<const char *>(buf.data()), size);
  };
  const auto limit = ccfbMetricLimit(900, 60);
  auto first = report(begin, limit, 80000);
  auto last = report(begin + limit, end - begin - limit, 400000);
  auto stats = host->feedback(last, now);
  ASSERT_TRUE(stats);
  EXPECT_EQ(stats->covered, packet_count - limit);
  EXPECT_EQ(stats->all_shards_timed_frames, 0u);
  stats = host->feedback(first, now + 5s);
  ASSERT_TRUE(stats && stats->peak_idr);
  EXPECT_EQ(stats->received, packet_count);
  EXPECT_EQ(stats->parity_received, 100u);
  EXPECT_EQ(stats->ce, 1u);
  EXPECT_EQ(stats->all_shards_timed_frames, 1u);
  EXPECT_NEAR(stats->peak_idr->rx_ms, 59.9, 1.0);

  // Recycle the wire IDs, then receive the old report again after new feedback.
  auto next = begin + 65536;
  host->prepare(65500 + 65536, packet_count, 4, false, 66000 + 65536);
  host->submitted(65500 + 65536, packet_count, now + 6s);
  auto latest = report(next + limit, packet_count - limit, 600000);
  stats = host->feedback(latest, now + 10s);
  ASSERT_TRUE(stats);
  EXPECT_EQ(stats->covered, 2 * packet_count - limit);
  EXPECT_FALSE(host->feedback(first, now + 15s));
}
