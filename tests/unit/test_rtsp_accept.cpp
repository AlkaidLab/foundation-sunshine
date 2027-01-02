/**
 * @file tests/unit/test_rtsp_accept.cpp
 * @brief RTSP listener recovery and shutdown with real loopback connections.
 */
#include <chrono>
#include <optional>
#include <string>
#include <utility>

#include <boost/asio.hpp>
#include <gtest/gtest.h>

using namespace std::chrono_literals;
using boost::asio::ip::tcp;

namespace rtsp_stream {
  void
  test_accept_error(const boost::system::error_code &ec, void (*probe)(boost::asio::io_context &, tcp::endpoint));
  bool
  test_shutdown_during_retry();
}  // namespace rtsp_stream

TEST(RtspAcceptTest, KeepsLaunchTicketAndAcceptsSuccessiveConnections) {
  rtsp_stream::test_accept_error(boost::asio::error::invalid_argument, [](boost::asio::io_context &io, tcp::endpoint endpoint) {
    ASSERT_FALSE(io.stopped());
    for (int seq = 1; seq <= 2; ++seq) {
      tcp::socket client { io };
      client.connect(endpoint);
      const auto cseq = "CSeq: " + std::to_string(seq);
      const auto request = "OPTIONS * RTSP/1.0\r\n" + cseq + "\r\n\r\n";
      boost::asio::write(client, boost::asio::buffer(request));

      std::string response;
      std::optional<boost::system::error_code> result;
      boost::asio::async_read_until(client, boost::asio::dynamic_buffer(response, 4096), "\r\n\r\n", [&result](auto ec, auto) {
        result = ec;
      });
      const auto deadline = std::chrono::steady_clock::now() + 2s;
      while (!result) {
        ASSERT_EQ(io.run_one_until(deadline), 1u);
      }
      ASSERT_FALSE(*result) << result->message();
      EXPECT_TRUE(response.starts_with("RTSP/1.0 200 OK"));
      EXPECT_NE(response.find(cseq + "\r\n"), std::string::npos);
    }
  });
}

TEST(RtspAcceptTest, DoesNotRetryCancelledAccept) {
  rtsp_stream::test_accept_error(boost::asio::error::operation_aborted, [](boost::asio::io_context &io, tcp::endpoint) {
    EXPECT_EQ(io.run_one_for(1s), 0u);
    EXPECT_TRUE(io.stopped());
  });
}

TEST(RtspAcceptTest, ShutdownCancelsPendingRetry) {
  EXPECT_TRUE(rtsp_stream::test_shutdown_during_retry());
}
