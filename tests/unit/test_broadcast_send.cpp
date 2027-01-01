#include "src/streaming/broadcast_send.h"
#include "src/streaming/control_packet.h"
#include "src/streaming/video_ccfb.h"
#include "src/streaming/video_pacing.h"

#include <array>
#include <chrono>
#include <cstring>
#include <future>
#include <string>
#include <string_view>
#include <vector>

#include <boost/asio/ip/address.hpp>
#include <gtest/gtest.h>

using namespace std::chrono_literals;

TEST(ControlPacket, RequiresCompleteTypeAndPreservesBinaryPayload) {
  alignas(std::uint16_t) std::uint8_t bytes[] { 0, 0, 0, 'a', 0, 'b' };
  const std::uint16_t type = 0x0305;
  std::memcpy(bytes + 1, &type, sizeof(type));
  EXPECT_FALSE(streaming::parse_control_packet(nullptr, 2));
  EXPECT_FALSE(streaming::parse_control_packet(bytes + 1, 0));
  EXPECT_FALSE(streaming::parse_control_packet(bytes + 1, 1));
  const auto empty = streaming::parse_control_packet(bytes + 1, 2);
  ASSERT_TRUE(empty);
  EXPECT_TRUE(empty->payload.empty());
  const auto message = streaming::parse_control_packet(bytes + 1, 5);
  ASSERT_TRUE(message);
  EXPECT_EQ(message->type, type);
  EXPECT_EQ(message->payload, std::string_view("a\0b", 3));
}

TEST(ControlPacket, LegacyInputHonorsBigEndianLength) {
  std::string data("\0\0\0\x10", 4);
  data.append(16, 'a');
  for (std::size_t i = 0; i < data.size(); ++i) {
    EXPECT_FALSE(streaming::parse_input_block(std::string_view(data).substr(0, i), 16));
  }
  const auto block = streaming::parse_input_block(data, 16);
  ASSERT_TRUE(block);
  EXPECT_EQ(*block, std::string(16, 'a'));
  data[3] = 15;
  EXPECT_FALSE(streaming::parse_input_block(data, 16));
}

TEST(ControlPacket, EncryptedLengthIncludesSequenceAndExcludesPrefix) {
  std::string data("\x18\0\x04\x03\x02\x01", 6);
  data.append(20, 'b');
  for (std::size_t i = 0; i < data.size(); ++i) {
    EXPECT_FALSE(streaming::parse_encrypted_control(std::string_view(data).substr(0, i), 20));
  }
  const auto message = streaming::parse_encrypted_control(data, 20);
  ASSERT_TRUE(message);
  EXPECT_EQ(message->seq, 0x01020304u);
  EXPECT_EQ(message->tagged_cipher, std::string(20, 'b'));
  data[0] = 23;
  EXPECT_FALSE(streaming::parse_encrypted_control(data, 20));
}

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

TEST(BroadcastSend, OnlyAcceptedIdrTailPacketsDelayTheNextFrame) {
  using pacer_t = streaming::video_pacer_t;
  const pacer_t::clock::time_point start {};
  constexpr std::size_t bytes = 1416;
  for (auto accepted : { 0u, 2u, 4u }) {
    batch_fixture_t f;
    const auto result = streaming::submit_video_batch(f.batch, [] { return true; }, [&](auto &batch) {
      batch.submitted_prefix = accepted;
      batch.would_block = accepted < batch.block_count;
      return !batch.would_block;
    }, [](auto &) { return false; });
    ASSERT_EQ(result.sent, accepted);
    pacer_t pacer(start);
    auto idr = pacer.begin_frame(start, false, true, 32'000'000, 877 * bytes, 16'666'666ns, true, 28 * bytes, 1);
    const auto now = pacer.due(idr, 877 - f.batch.block_count, bytes);
    idr.note_submission(result.sent, bytes, now);
    pacer.end_frame(idr, 877, bytes, now);
    const auto next = pacer.begin_frame(now, true, false, 0, 15 * bytes, 16'666'666ns);
    EXPECT_EQ(next.start - now, streaming::video_packet_slot(accepted, bytes, idr.tail_rate_bps));
  }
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
  host->submitted(65534, 2, now, 1200);
  host->submitted(65536, 1, now + 2ms, 1200);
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
  host->submitted(1, 1, now, 1200);
  host->finish(0);
  stats = host->feedback(wire, now + 5s);
  ASSERT_TRUE(stats);
  EXPECT_EQ(stats->sent, 1u);
  EXPECT_EQ(stats->received, 1u);
  EXPECT_EQ(stats->ce, 1u);
  EXPECT_EQ(stats->all_shards_timed_frames, 1u);
}

TEST(VideoCcfb, DiagnosticCadencePreservesFeedbackAndRejectsInvalidReports) {
  for (const auto interval : {5000ms, streaming::video_ccfb_t::observation_interval}) {
    auto host = std::make_unique<streaming::video_ccfb_t>();
    const auto now = streaming::video_ccfb_t::clock::time_point {} + 1s;
    host->prepare(10, 2, 1, false, 12);
    host->submitted(10, 2, now, 1200);
    host->finish(1);
    std::array<std::uint8_t, 24> report { 0x8b, 205, 0, 5, 0, 0, 0, 1, 0, 0, 0, 0, 0, 10, 0, 2, 0x80, 0, 0, 0, 0, 0, 0, 0 };
    const std::string_view wire { reinterpret_cast<const char *>(report.data()), report.size() };
    const auto send = [&](auto when, std::string_view payload) {
      return interval == 5s ? host->feedback(payload, when) : host->feedback(payload, when, interval);
    };
    auto stats = send(now, wire);
    ASSERT_TRUE(stats);
    EXPECT_EQ(stats->received, 1u);

    // A rate-limited report must still repair the ledger.
    ccfbPut16(report.data() + 18, 0x8000);
    EXPECT_FALSE(send(now + 25ms, wire));
    EXPECT_FALSE(send(now + interval - 1ms, wire));

    // Neither malformed nor unmatched feedback may consume a due sample.
    EXPECT_FALSE(send(now + interval, wire.substr(0, 1)));
    ccfbPut16(report.data() + 12, 100);
    EXPECT_FALSE(send(now + interval, wire));
    ccfbPut16(report.data() + 12, 10);
    for (const auto when : {now + interval, now + 2 * interval}) {
      stats = send(when, wire);
      ASSERT_TRUE(stats);
      EXPECT_EQ(stats->sent, 2u);
      EXPECT_EQ(stats->covered, 2u);
      EXPECT_EQ(stats->received, 2u);
      EXPECT_EQ(stats->all_shards_timed_frames, 1u);
    }
  }
}

TEST(VideoCcfb, DebugObservationCadenceIsIndependentFromStatsCadence) {
  auto host = std::make_unique<streaming::video_ccfb_t>();
  const auto now = streaming::video_ccfb_t::clock::time_point {} + 1s;
  host->prepare(10, 2, 1, false, 12);
  host->submitted(10, 2, now, 1200);
  std::array<std::uint8_t, 24> report { 0x8b, 205, 0, 5, 0, 0, 0, 1, 0, 0, 0, 0, 0, 10, 0, 2, 0x80, 0, 0, 0, 0, 0, 0, 0 };
  const std::string_view wire { reinterpret_cast<const char *>(report.data()), report.size() };

  bool matched = false;
  const auto stats = host->feedback(wire, now, 5s, &matched);
  ASSERT_TRUE(matched);
  ASSERT_TRUE(stats);
  EXPECT_TRUE(host->observe_if_due(now));

  matched = true;
  EXPECT_FALSE(host->feedback(wire.substr(0, 1), now + 249ms, 5s, &matched));
  EXPECT_FALSE(matched);

  matched = false;
  EXPECT_FALSE(host->feedback(wire, now + 249ms, 5s, &matched));
  EXPECT_TRUE(matched);
  EXPECT_FALSE(host->observe_if_due(now + 249ms));

  matched = false;
  EXPECT_FALSE(host->feedback(wire, now + 250ms, 5s, &matched));
  EXPECT_TRUE(matched);
  EXPECT_TRUE(host->observe_if_due(now + 250ms));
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
  host->submitted(65500, packet_count, now, 1200);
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
  host->submitted(65500 + 65536, packet_count, now + 6s, 1200);
  auto latest = report(next + limit, packet_count - limit, 600000);
  stats = host->feedback(latest, now + 10s);
  ASSERT_TRUE(stats);
  EXPECT_EQ(stats->covered, 2 * packet_count - limit);
  EXPECT_FALSE(host->feedback(first, now + 15s));
}

TEST(BroadcastSend, ObservesIndividualSocketCallsAndUnreportedFallbackOnlyOnce) {
  for (bool complete : {true, false}) {
    batch_fixture_t f;
    std::vector<std::pair<std::size_t, std::size_t>> records;
    auto result = streaming::submit_video_batch(f.batch, [] { return true; }, [&](auto &request) {
      request.notify_submitted(0, 2);
      // The successful prefix must be observed before another socket call.
      EXPECT_EQ(records.size(), 1u);
      if (complete) {
        request.notify_submitted(2, 2);
        EXPECT_EQ(records.size(), 2u);
        return true;
      }
      request.submitted_prefix = 2;
      return false;
    }, [](auto &) { return true; }, [&](auto offset, auto count) {
      records.emplace_back(offset, count);
    });
    EXPECT_EQ(result.sent, 4u);
    using range_t = std::pair<std::size_t, std::size_t>;
    if (complete) {
      EXPECT_EQ(records, (std::vector<range_t> {{ f.batch.block_offset, 2 }, { f.batch.block_offset + 2, 2 }}));
    }
    else {
      EXPECT_EQ(records, (std::vector<range_t> {{ f.batch.block_offset, 2 }, { f.batch.block_offset + 2, 1 }, { f.batch.block_offset + 3, 1 }}));
    }
    EXPECT_EQ(f.batch.on_submitted, nullptr);
  }
}

TEST(BroadcastSend, StopsOnBackpressureAfterObservedPrefix) {
  batch_fixture_t f;
  std::size_t observed = 0;
  auto result = streaming::submit_video_batch(f.batch, [] { return true; }, [](auto &request) {
    request.notify_submitted(0, 2);
    request.submitted_prefix = 2;
    request.would_block = true;
    return false;
  }, [](auto &) {
    ADD_FAILURE() << "Would-block must not retry the tail";
    return true;
  }, [&](auto, auto count) { observed += count; });
  EXPECT_EQ(observed, 2u);
  EXPECT_EQ(result.sent, 2u);
  EXPECT_EQ(result.dropped_for_backpressure, 2u);
}

TEST(VideoCcfb, ObservesSettledSendCohortsWithoutTreatingUnknownAsLoss) {
  using host_t = streaming::video_ccfb_t;
  auto host = std::make_unique<host_t>();
  auto client = std::make_unique<CCFB_RECEIVER>();
  const auto epoch = host_t::clock::time_point {} + 10s;
  const auto submit = [&](std::uint64_t seq, auto offset, std::size_t bytes) {
    host->prepare(seq, 1, seq, false, seq + 1);
    host->submitted(seq, 1, epoch + offset, bytes);
    host->finish(seq);
  };
  EXPECT_FALSE(host->observe(epoch + 750ms).recent.retained);
  submit(65534, 0ms, 1200);
  submit(65535, 100ms, 1000);
  submit(65536, 250ms, 1100);
  submit(65537, 300ms, 1300);
  submit(65538, 350ms, 1400);
  submit(65539, 450ms, 1500);
  // Both RTP sequence and compact NTP cross their wrap boundary.
  constexpr std::uint64_t base_us = 65536ULL * 1000000 - 300000;
  ccfbRecord(client.get(), 65534, 65534, base_us + 20000, 0);
  ccfbRecord(client.get(), 65535, 65535, base_us + 120000, 0);
  ccfbRecord(client.get(), 0, 65536, base_us + 310000, 3);
  ccfbRecord(client.get(), 2, 65538, base_us + 410000, 0);
  auto report = [&](std::int64_t begin, unsigned count, std::uint64_t time_us) {
    std::array<std::uint8_t, CCFB_MAX_BYTES> buf;
    auto size = ccfbEncode(client.get(), begin, count, time_us, ccfbCompactNtp(time_us), buf.data());
    return std::string(reinterpret_cast<const char *>(buf.data()), size);
  };
  const auto wire = report(65536 + 65534, 5, base_us + 500000);
  host->feedback(wire, epoch + 600ms);
  auto o = host->observe(epoch + 750ms);
  EXPECT_TRUE(o.earlier.retained && o.recent.retained);
  EXPECT_EQ(o.earlier.sent, 2u);
  EXPECT_EQ(o.earlier.received, 2u);
  EXPECT_EQ(o.earlier.submitted_bytes, 2200u);
  EXPECT_EQ(o.earlier.confirmed_bytes, 2200u);
  EXPECT_EQ(o.recent.sent, 4u);
  EXPECT_EQ(o.recent.covered, 3u);
  EXPECT_EQ(o.recent.received, 2u);
  EXPECT_EQ(o.recent.ce, 1u);
  EXPECT_EQ(o.recent.timed, 2u);
  EXPECT_EQ(o.recent.submitted_bytes, 5300u);
  EXPECT_EQ(o.recent.confirmed_bytes, 2500u);
  ASSERT_TRUE(o.relative_delay_change_ms);
  EXPECT_NEAR(*o.relative_delay_change_ms, 40.0, 1.1);
  ASSERT_TRUE(o.newest_covered_submit_age_ms);
  EXPECT_DOUBLE_EQ(*o.newest_covered_submit_age_ms, 400.0);

  // A repair updates an existing hole; a duplicate does not refresh its age.
  ccfbRecord(client.get(), 1, 65537, base_us + 360000, 0);
  host->feedback(report(65536 + 65537, 1, base_us + 600000), epoch + 750ms);
  o = host->observe(epoch + 750ms);
  EXPECT_EQ(o.recent.received, 3u);
  EXPECT_EQ(o.recent.confirmed_bytes, 3800u);
  EXPECT_EQ(o.recent.sent - o.recent.covered, 1u);
  EXPECT_EQ(o.recent.covered - o.recent.received, 0u);
  host->feedback(wire, epoch + 760ms);
  EXPECT_EQ(host->observe(epoch + 760ms).newest_covered_submit_age_ms, 410.0);
  EXPECT_EQ(host->observe(epoch + 2000ms).newest_covered_submit_age_ms, 1650.0);
}

TEST(VideoCcfb, ObservationMarksEvictedCohortIncomplete) {
  using host_t = streaming::video_ccfb_t;
  auto host = std::make_unique<host_t>();
  const auto now = host_t::clock::time_point {} + 10s;
  host->prepare(0, 16384, 0, false, 16384);
  host->submitted(0, 16384, now, 1000);
  host->finish(0);
  host->prepare(16384, 1, 1, false, 16385);
  host->submitted(16384, 1, now + 300ms, 1000);
  host->finish(1);
  const auto o = host->observe(now + 750ms);
  EXPECT_FALSE(o.earlier.retained);
  EXPECT_TRUE(o.recent.retained);
  EXPECT_FALSE(o.relative_delay_change_ms);
}

TEST(VideoCcfb, ObservationCountsOnlySubmittedPacketsAfterRacingFeedback) {
  using host_t = streaming::video_ccfb_t;
  auto host = std::make_unique<host_t>();
  auto client = std::make_unique<CCFB_RECEIVER>();
  const auto now = host_t::clock::time_point {} + 10s;
  host->prepare(0, 1, 0, false, 1);
  host->submitted(0, 1, now, 1000);
  host->finish(0);
  host->prepare(1, 2, 1, false, 3);
  ccfbRecord(client.get(), 1, 1, 200000, 3);
  ccfbRecord(client.get(), 2, 1, 200000, 3);
  std::array<std::uint8_t, CCFB_MAX_BYTES> buf;
  auto size = ccfbEncode(client.get(), 65537, 2, 210000, ccfbCompactNtp(210000), buf.data());
  host->feedback({ reinterpret_cast<const char *>(buf.data()), size }, now + 250ms);
  host->submitted(2, 1, now + 300ms, 1250);
  host->finish(1);
  const auto o = host->observe(now + 750ms);
  EXPECT_EQ(o.recent.sent, 1u);
  EXPECT_EQ(o.recent.covered, 1u);
  EXPECT_EQ(o.recent.received, 1u);
  EXPECT_EQ(o.recent.ce, 1u);
  EXPECT_EQ(o.recent.confirmed_bytes, 1250u);
}
