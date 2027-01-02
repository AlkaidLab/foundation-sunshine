/**
 * @file tests/unit/test_stream.cpp
 * @brief Test src/stream.*
 */

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include <src/config.h>
#include <src/network.h>
#include <src/stream.h>

namespace stream {
  std::optional<std::array<std::uint32_t, 3>>
  test_accepted_peer_timeout();

  std::vector<uint8_t>
  concat_and_insert(uint64_t insert_size, uint64_t slice_size, const std::string_view &data1, const std::string_view &data2);
}  // namespace stream

#include "../tests_common.h"

TEST(StreamControlTests, ConfiguresPeerTimeoutOnConnect) {
  using namespace std::chrono_literals;
  const auto original_timeout = config::stream.ping_timeout;
  const auto original_address = config::sunshine.bind_address;
  auto restore = util::fail_guard([&] {
    config::stream.ping_timeout = original_timeout;
    config::sunshine.bind_address = original_address;
  });
  config::sunshine.bind_address = "127.0.0.1";

  struct expected_t {
    std::chrono::milliseconds ping_timeout;
    std::uint32_t minimum;
    std::uint32_t maximum;
  };
  for (const auto &[timeout, minimum, maximum] : {
         expected_t { 0ms, 5000, 30000 },
         expected_t { 1000ms, 5000, 30000 },
         expected_t { 10000ms, 10000, 30000 },
         expected_t { 45000ms, 45000, 45000 },
       }) {
    SCOPED_TRACE(timeout.count());
    config::stream.ping_timeout = timeout;
    const auto peer = stream::test_accepted_peer_timeout();
    ASSERT_TRUE(peer);
    const auto &[actual_minimum, actual_maximum, limit] = *peer;
    EXPECT_EQ(actual_minimum, minimum);
    EXPECT_EQ(actual_maximum, maximum);
    EXPECT_EQ(limit, ENET_PEER_TIMEOUT_LIMIT);
  }
}

TEST(ConcatAndInsertTests, ConcatNoInsertionTest) {
  char b1[] = { 'a', 'b' };
  char b2[] = { 'c', 'd', 'e' };
  auto res = stream::concat_and_insert(0, 2, std::string_view { b1, sizeof(b1) }, std::string_view { b2, sizeof(b2) });
  auto expected = std::vector<uint8_t> { 'a', 'b', 'c', 'd', 'e' };
  ASSERT_EQ(res, expected);
}

TEST(ConcatAndInsertTests, ConcatLargeStrideTest) {
  char b1[] = { 'a', 'b' };
  char b2[] = { 'c', 'd', 'e' };
  auto res = stream::concat_and_insert(1, sizeof(b1) + sizeof(b2) + 1, std::string_view { b1, sizeof(b1) }, std::string_view { b2, sizeof(b2) });
  auto expected = std::vector<uint8_t> { 0, 'a', 'b', 'c', 'd', 'e' };
  ASSERT_EQ(res, expected);
}

TEST(ConcatAndInsertTests, ConcatSmallStrideTest) {
  char b1[] = { 'a', 'b' };
  char b2[] = { 'c', 'd', 'e' };
  auto res = stream::concat_and_insert(1, 1, std::string_view { b1, sizeof(b1) }, std::string_view { b2, sizeof(b2) });
  auto expected = std::vector<uint8_t> { 0, 'a', 0, 'b', 0, 'c', 0, 'd', 0, 'e' };
  ASSERT_EQ(res, expected);
}

TEST(VideoRtpTimestampTests, UsesNinetyKilohertzClock) {
  const auto epoch = std::chrono::steady_clock::time_point {};

  EXPECT_EQ(stream::video_rtp_timestamp(epoch + std::chrono::seconds(1), epoch), 90'000u);
  EXPECT_EQ(stream::video_rtp_timestamp(epoch + std::chrono::milliseconds(20), epoch), 1'800u);
}

TEST(VideoRtpTimestampTests, RoundsBeforeApplyingRtpWraparound) {
  const auto epoch = std::chrono::steady_clock::time_point {};

  EXPECT_EQ(stream::video_rtp_timestamp(epoch - std::chrono::microseconds(1), epoch), 0u);
  EXPECT_EQ(
    stream::video_rtp_timestamp(epoch - std::chrono::milliseconds(20), epoch),
    std::numeric_limits<std::uint32_t>::max() - 1'799u);
}

TEST(VideoRtpTimestampTests, WrapsForwardPastUint32Max) {
  using rtp_tick = std::chrono::duration<std::int64_t, std::ratio<1, 90'000>>;
  const auto epoch = std::chrono::steady_clock::time_point {};
  const auto wrap_time = epoch +
                         std::chrono::round<std::chrono::steady_clock::duration>(
                           rtp_tick { std::int64_t { 1 } << 32 });

  EXPECT_EQ(stream::video_rtp_timestamp(wrap_time, epoch), 0u);
}
