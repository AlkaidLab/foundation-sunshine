#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <semaphore>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/write.hpp>

#ifdef _WIN32
  #include <windows.h>
#endif

#include "src/remote_connect/connector_status.h"

namespace {
  using namespace std::chrono_literals;

  using remote_connect::connector_status::connector_t;
  using remote_connect::connector_status::failure_e;
  using remote_connect::connector_status::parse;
  using remote_connect::connector_status::query;
  using remote_connect::connector_status::reply_t;
  using remote_connect::connector_status::target_t;

  // Enum values as the core sends them.
  constexpr std::uint32_t connected = 0;
  constexpr std::uint32_t disconnected = 1;
  constexpr std::uint32_t connecting = 2;
  constexpr std::uint32_t handshake_closed = 1;
  constexpr std::uint32_t timed_out = 2;
  constexpr std::uint32_t refused = 3;
  constexpr std::uint32_t other = 4;

  const std::vector<std::string> bound_peers {
    "tcp://node.example:11010", "udp://node.example:11010", "udp://missing.example:11010"
  };

  connector_t
  entry(const char *url, std::uint32_t status, std::optional<std::uint32_t> failure = std::nullopt) {
    return {url, status, failure};
  }

  // Test-side protobuf and frame writers, independent of the reader under test.
  namespace wire {
    std::vector<std::uint8_t>
    str(std::string_view text) {
      return {text.begin(), text.end()};
    }

    void
    varint(std::vector<std::uint8_t> &out, std::uint64_t value) {
      while (value >= 0x80) {
        out.push_back(static_cast<std::uint8_t>(value) | 0x80);
        value >>= 7;
      }
      out.push_back(static_cast<std::uint8_t>(value));
    }

    void
    uint(std::vector<std::uint8_t> &out, unsigned number, std::uint64_t value) {
      varint(out, number << 3);
      varint(out, value);
    }

    void
    bytes(std::vector<std::uint8_t> &out, unsigned number, const std::vector<std::uint8_t> &value) {
      varint(out, number << 3 | 2);
      varint(out, value.size());
      out.insert(out.end(), value.begin(), value.end());
    }

    void
    le32(std::vector<std::uint8_t> &out, std::uint32_t value) {
      for (unsigned index = 0; index < 4; index++) {
        out.push_back(static_cast<std::uint8_t>(value >> (index * 8)));
      }
    }

    std::uint32_t
    le32(std::span<const std::uint8_t> bytes) {
      std::uint32_t value = 0;
      for (unsigned index = 0; index < 4; index++) {
        value |= static_cast<std::uint32_t>(bytes[index]) << (index * 8);
      }
      return value;
    }

    std::vector<std::uint8_t>
    connector(const char *url, std::uint64_t status, std::optional<std::uint64_t> failure = std::nullopt) {
      std::vector<std::uint8_t> address;
      bytes(address, 1, str(url));
      std::vector<std::uint8_t> entry;
      bytes(entry, 1, address);
      uint(entry, 2, status);
      if (failure) {
        uint(entry, 3, *failure);
      }
      return entry;
    }

    std::vector<std::uint8_t>
    rpc_error(std::uint64_t kind) {
      std::vector<std::uint8_t> detail;
      bytes(detail, 1, str("denied"));
      std::vector<std::uint8_t> error;
      bytes(error, kind, detail);
      std::vector<std::uint8_t> response;
      bytes(response, 2, error);
      return response;
    }

    std::vector<std::uint8_t>
    list(const std::vector<std::vector<std::uint8_t>> &connectors) {
      std::vector<std::uint8_t> response;
      std::vector<std::uint8_t> list;
      for (const auto &connector : connectors) {
        bytes(list, 1, connector);
      }
      bytes(response, 1, list);
      return response;
    }

    std::vector<std::uint8_t>
    piece(const std::vector<std::uint8_t> &body, std::uint64_t total, std::uint64_t index, bool is_request = false,
          std::optional<std::uint64_t> algorithm = 1, std::uint64_t transaction = 1) {
      std::vector<std::uint8_t> packet;
      uint(packet, 1, 1);
      uint(packet, 2, 1);
      uint(packet, 3, transaction);
      bytes(packet, 5, body);
      uint(packet, 6, is_request);
      uint(packet, 7, total);
      uint(packet, 8, index);
      if (algorithm) {
        std::vector<std::uint8_t> compression;
        uint(compression, 1, *algorithm);
        uint(compression, 2, 2);
        bytes(packet, 10, compression);
      }
      return packet;
    }

    std::vector<std::uint8_t>
    frame(const std::vector<std::uint8_t> &packet, std::uint8_t type = 9) {
      std::vector<std::uint8_t> out;
      le32(out, static_cast<std::uint32_t>(16 + packet.size()));
      le32(out, 1);
      le32(out, 1);
      out.push_back(type);
      out.push_back(0);
      out.push_back(1);
      out.push_back(0);
      le32(out, static_cast<std::uint32_t>(packet.size()));
      out.insert(out.end(), packet.begin(), packet.end());
      return out;
    }

    std::vector<std::uint8_t>
    concat(std::vector<std::uint8_t> first, const std::vector<std::uint8_t> &second) {
      first.insert(first.end(), second.begin(), second.end());
      return first;
    }

    // Walks the fields of one message; the reader under test has its own.
    class fields_t {
    public:
      explicit fields_t(std::span<const std::uint8_t> data): data_(data) {}

      bool
      next(std::uint64_t &number, std::uint64_t &varint, std::span<const std::uint8_t> &bytes) {
        if (offset_ == data_.size()) {
          return false;
        }
        const auto key = varint_();
        number = key >> 3;
        varint = 0;
        bytes = {};
        if ((key & 7) == 0) {
          varint = varint_();
        }
        else {
          const auto length = varint_();
          bytes = data_.subspan(offset_, static_cast<std::size_t>(length));
          offset_ += static_cast<std::size_t>(length);
        }
        return true;
      }

    private:
      std::uint64_t
      varint_() {
        std::uint64_t value = 0;
        for (unsigned shift = 0;; shift += 7) {
          const auto byte = data_[offset_++];
          value |= static_cast<std::uint64_t>(byte & 0x7f) << shift;
          if (!(byte & 0x80)) {
            return value;
          }
        }
      }

      std::span<const std::uint8_t> data_;
      std::size_t offset_ = 0;
    };
  }  // namespace wire

  target_t
  local_target(std::uint16_t port) {
#ifdef _WIN32
    return {port, bound_peers, GetCurrentProcessId()};
#else
    return {port, bound_peers, 0};
#endif
  }

  // Serves one portal connection the way the core does: take one frame, then
  // answer or close. Every wait is bounded so a failing test cannot hang.
  class fake_portal_t {
  public:
    using answer_t = std::function<std::vector<std::uint8_t>(const std::vector<std::uint8_t> &request)>;

    explicit fake_portal_t(answer_t answer): server_([this, answer = std::move(answer)] { serve(answer); }) {
      EXPECT_TRUE(listening_.try_acquire_for(3s)) << "portal did not listen";
    }

    std::uint16_t
    port() const {
      return port_;
    }

    std::vector<std::uint8_t>
    request() const {
      std::lock_guard lock(mutex_);
      return request_;
    }

  private:
    void
    serve(const answer_t &answer) {
      namespace asio = boost::asio;
      asio::io_context io;
      boost::system::error_code ignored;
      asio::ip::tcp::acceptor acceptor(io);
      acceptor.open(asio::ip::tcp::v4(), ignored);
      acceptor.bind({asio::ip::address_v4::loopback(), 0}, ignored);
      acceptor.listen(asio::socket_base::max_listen_connections, ignored);
      port_ = acceptor.local_endpoint(ignored).port();
      listening_.release();
      if (!port_) {
        return;
      }
      asio::ip::tcp::socket socket(io);
      acceptor.async_accept(socket, [](const boost::system::error_code &) {});
      io.run_for(3s);
      if (!socket.is_open()) {
        return;
      }
      std::array<std::uint8_t, 4> length;
      boost::system::error_code error;
      asio::read(socket, asio::buffer(length), error);
      std::vector<std::uint8_t> frame(length.begin(), length.end());
      if (!error) {
        std::vector<std::uint8_t> body(wire::le32(length), 0);
        asio::read(socket, asio::buffer(body), error);
        frame.insert(frame.end(), body.begin(), body.end());
        if (!error) {
          std::lock_guard lock(mutex_);
          request_ = frame;
        }
      }
      const auto response = error ? std::vector<std::uint8_t> {} : answer(frame);
      if (!response.empty()) {
        asio::write(socket, asio::buffer(response), ignored);
      }
      socket.shutdown(asio::ip::tcp::socket::shutdown_both, ignored);
      socket.close(ignored);
    }

    std::uint16_t port_ = 0;
    std::binary_semaphore listening_ {0};
    std::vector<std::uint8_t> request_;
    mutable std::mutex mutex_;
    std::jthread server_;
  };
}  // namespace

TEST(ConnectorStatus, MatchesOnlyAppliedPeersInBindingOrder) {
  const auto peers = parse({
    entry("udp://NODE.example:11010/", connected),
    entry("tcp://node.example:11010", disconnected, handshake_closed),
    entry("udp://other.example:11010", connecting),
  }, bound_peers);

  ASSERT_TRUE(peers);
  ASSERT_EQ(peers->size(), 3u);
  EXPECT_EQ(peers->at(0).peer, bound_peers[0]);
  EXPECT_EQ(peers->at(0).state, "disconnected");
  EXPECT_EQ(peers->at(0).error, "handshake_closed");
  EXPECT_EQ(peers->at(1).peer, bound_peers[1]);
  EXPECT_EQ(peers->at(1).state, "connected");
  EXPECT_FALSE(peers->at(1).error);
  EXPECT_EQ(peers->at(2).state, "unknown");
}

TEST(ConnectorStatus, RejectsTwoConnectorsForOneBinding) {
  EXPECT_FALSE(parse({
    entry("udp://node.example:11010", connected),
    entry("udp://NODE.example:11010/", connected),
  }, bound_peers));
}

TEST(ConnectorStatus, ExposesFailureCodesOnlyWhileTheCoreRetries) {
  const auto peers = parse({
    entry("udp://node.example:11010", connecting, timed_out),
    entry("tcp://node.example:11010", disconnected, 0),
    entry("udp://missing.example:11010", connected, refused),
  }, bound_peers);
  ASSERT_TRUE(peers);
  EXPECT_EQ(peers->at(1).state, "connecting");
  EXPECT_EQ(peers->at(1).error, "timeout");
  EXPECT_EQ(peers->at(0).state, "disconnected");
  EXPECT_FALSE(peers->at(0).error);
  EXPECT_EQ(peers->at(2).state, "connected");
  EXPECT_FALSE(peers->at(2).error);
}

TEST(ConnectorStatus, LeavesUnreadableStatesUnknown) {
  const auto peers = parse({entry("udp://node.example:11010", 9, other)}, bound_peers);
  ASSERT_TRUE(peers);
  EXPECT_EQ(peers->at(1).state, "unknown");
  EXPECT_FALSE(peers->at(1).error);
}

TEST(ConnectorStatusWire, FramesListConnectorTheWayThePortalExpectsIt) {
  const auto request = remote_connect::connector_status::list_connectors_frame(1, 1000);
  ASSERT_EQ(request.size(), 85u);
  // [u32 body length][peer manager header][RpcPacket]
  const std::span<const std::uint8_t> request_bytes(request);
  EXPECT_EQ(wire::le32(request_bytes.first(4)), 81u);
  EXPECT_EQ(wire::le32(request_bytes.subspan(4, 4)), 1u);
  EXPECT_EQ(wire::le32(request_bytes.subspan(8, 4)), 1u);
  EXPECT_EQ(request[12], 8);
  EXPECT_EQ(request[14], 1);
  EXPECT_EQ(wire::le32(request_bytes.subspan(16, 4)), 65u);

  wire::fields_t packet(request_bytes.subspan(20));
  std::uint64_t number, varint, method_index = 99;
  std::span<const std::uint8_t> bytes, descriptor, rpc_request, compression;
  bool is_request = false, total = false;
  while (packet.next(number, varint, bytes)) {
    switch (number) {
      case 1: EXPECT_EQ(varint, 1u); break;
      case 2: EXPECT_EQ(varint, 1u); break;
      case 3: EXPECT_EQ(varint, 1u); break;
      case 4: descriptor = bytes; break;
      case 5: rpc_request = bytes; break;
      case 6: is_request = varint; break;
      case 7: total = varint == 1; break;
      case 10: compression = bytes; break;
      default: FAIL() << "unexpected field " << number;
    }
  }
  EXPECT_TRUE(is_request);
  EXPECT_TRUE(total);

  wire::fields_t service(descriptor);
  std::vector<std::string_view> names;
  std::uint64_t timeout = 0;
  while (service.next(number, varint, bytes)) {
    if (number == 2 || number == 3) {
      names.emplace_back(reinterpret_cast<const char *>(bytes.data()), bytes.size());
    }
    else if (number == 4) {
      method_index = varint;
    }
    else {
      FAIL() << "unexpected descriptor field " << number;
    }
  }
  EXPECT_EQ(names, (std::vector<std::string_view> {"ConnectorManageRpc", "ConnectorManageRpc"}));
  EXPECT_EQ(method_index, 1u);

  wire::fields_t inner(rpc_request);
  while (inner.next(number, varint, bytes)) {
    if (number == 3) {
      timeout = varint;
    }
    else {
      FAIL() << "unexpected RpcRequest field " << number;
    }
  }
  EXPECT_EQ(timeout, 1000u);

  wire::fields_t algo(compression);
  std::vector<std::uint64_t> algorithms;
  while (algo.next(number, varint, bytes)) {
    algorithms.push_back(varint);
  }
  EXPECT_EQ(algorithms, (std::vector<std::uint64_t> {1, 1}));
}

TEST(ConnectorStatusWire, AssemblesReplyPiecesInAnyOrder) {
  const auto body = wire::list({wire::connector("udp://node.example:11010/", connected)});
  const auto first = wire::piece(std::vector<std::uint8_t>(body.begin(), body.begin() + 3), 2, 0);
  const auto second = wire::piece(std::vector<std::uint8_t>(body.begin() + 3, body.end()), 2, 1, false);
  reply_t reply(1);
  EXPECT_EQ(reply.feed(second), failure_e::none);
  EXPECT_FALSE(reply.complete());
  EXPECT_EQ(reply.feed(first), failure_e::none);
  ASSERT_TRUE(reply.complete());

  std::vector<connector_t> connectors;
  std::optional<std::uint32_t> kind = 1;
  EXPECT_EQ(reply.finish(connectors, kind), failure_e::none);
  EXPECT_FALSE(kind);
  ASSERT_EQ(connectors.size(), 1u);
  EXPECT_EQ(connectors[0].url, "udp://node.example:11010/");
  EXPECT_EQ(connectors[0].status, connected);
  EXPECT_FALSE(connectors[0].failure);
}

TEST(ConnectorStatusWire, DecodesConnectorFailures) {
  std::vector<connector_t> connectors;
  std::optional<std::uint32_t> kind;
  reply_t reply(1);
  EXPECT_EQ(reply.feed(wire::piece(wire::list({
    wire::connector("tcp://a.example:1", disconnected, handshake_closed),
    wire::connector("udp://b.example:2", connecting, timed_out),
    wire::connector("udp://c.example:3", disconnected, 0),
  }), 1, 0)), failure_e::none);
  EXPECT_EQ(reply.finish(connectors, kind), failure_e::none);
  ASSERT_EQ(connectors.size(), 3u);
  EXPECT_EQ(connectors[0].failure, handshake_closed);
  EXPECT_EQ(connectors[1].failure, timed_out);
  EXPECT_FALSE(connectors[2].failure);

  reply_t invalid(1);
  EXPECT_EQ(invalid.feed(wire::piece(wire::list({wire::connector("tcp://a.example:1", connected, 9)}), 1, 0)), failure_e::none);
  EXPECT_EQ(invalid.finish(connectors, kind), failure_e::protocol);
}

TEST(ConnectorStatusWire, RejectsForeignMalformedAndCompressedPackets) {
  const auto body = wire::list({});
  reply_t foreign(1);
  EXPECT_EQ(foreign.feed(wire::piece(body, 1, 0, false, 1, 2)), failure_e::protocol);
  reply_t echo(1);
  EXPECT_EQ(echo.feed(wire::piece(body, 1, 0, true)), failure_e::protocol);
  reply_t compressed(1);
  EXPECT_EQ(compressed.feed(wire::piece(body, 1, 0, false, 2)), failure_e::unsupported);
  reply_t plain(1);
  EXPECT_EQ(plain.feed(wire::piece(body, 1, 0, false, std::nullopt)), failure_e::none);
  reply_t duplicate(1);
  EXPECT_EQ(duplicate.feed(wire::piece(body, 2, 0)), failure_e::none);
  EXPECT_EQ(duplicate.feed(wire::piece(body, 2, 0)), failure_e::protocol);
  reply_t misplaced(1);
  EXPECT_EQ(misplaced.feed(wire::piece(body, 2, 2)), failure_e::protocol);
  reply_t truncated(1);
  EXPECT_EQ(truncated.feed(std::vector<std::uint8_t> {}), failure_e::protocol);
  EXPECT_EQ(truncated.feed(std::vector<std::uint8_t> {0x7f}), failure_e::protocol);
  EXPECT_EQ(truncated.feed(std::vector<std::uint8_t> {0x22, 0x10, 0x01}), failure_e::protocol);
}

TEST(ConnectorStatusWire, ReportsRpcErrorsByKind) {
  std::vector<connector_t> connectors;
  std::optional<std::uint32_t> kind;
  reply_t reply(1);
  EXPECT_EQ(reply.feed(wire::piece(wire::rpc_error(6), 1, 0)), failure_e::none);
  EXPECT_EQ(reply.finish(connectors, kind), failure_e::rpc_error);
  EXPECT_EQ(kind, 6u);

  reply_t invalid(1);
  EXPECT_EQ(invalid.feed(wire::piece(wire::rpc_error(0), 1, 0)), failure_e::none);
  kind.reset();
  EXPECT_EQ(invalid.finish(connectors, kind), failure_e::protocol);
}

TEST(ConnectorStatusQuery, ReadsTheBindingStatesFromThePortal) {
  const auto body = wire::list({
    wire::connector("udp://NODE.example:11010/", connected),
    wire::connector("tcp://node.example:11010", disconnected, handshake_closed),
    wire::connector("udp://other.example:11010", connecting),
  });
  const auto first = wire::piece(std::vector<std::uint8_t>(body.begin(), body.begin() + 4), 2, 0);
  const auto second = wire::piece(std::vector<std::uint8_t>(body.begin() + 4, body.end()), 2, 1, false);
  fake_portal_t portal([&](const std::vector<std::uint8_t> &) {
    return wire::concat(wire::frame(first), wire::frame(second));
  });
  const auto result = query(local_target(portal.port()), 2s);
  EXPECT_EQ(result.failure, failure_e::none) << remote_connect::connector_status::describe(result.failure);
  ASSERT_EQ(result.peers.size(), 3u);
  EXPECT_EQ(result.peers[0].state, "disconnected");
  EXPECT_EQ(result.peers[0].error, "handshake_closed");
  EXPECT_EQ(result.peers[1].state, "connected");
  EXPECT_EQ(result.peers[2].state, "unknown");
  // The reader sent exactly one ListConnector request.
  const auto request = portal.request();
  ASSERT_EQ(request.size(), 85u);
  EXPECT_EQ(request, remote_connect::connector_status::list_connectors_frame(1, 1000));
}

#ifdef _WIN32
TEST(ConnectorStatusQuery, RejectsAnotherProcessBeforeSendingTheRequest) {
  fake_portal_t portal([](const auto &) { return std::vector<std::uint8_t> {}; });
  auto target = local_target(portal.port());
  ++target.process_id;
  EXPECT_EQ(query(target, 2s).failure, failure_e::owner_mismatch);
  EXPECT_TRUE(portal.request().empty());
}
#endif

TEST(ConnectorStatusQuery, ReportsAnAbsentPortalWithinTheBudget) {
  namespace asio = boost::asio;
  asio::io_context io;
  boost::system::error_code ignored;
  asio::ip::tcp::acceptor probe(io);
  probe.open(asio::ip::tcp::v4(), ignored);
  probe.bind({asio::ip::address_v4::loopback(), 0}, ignored);
  probe.listen(asio::socket_base::max_listen_connections, ignored);
  const auto unused_port = probe.local_endpoint(ignored).port();
  probe.close(ignored);

  const auto started = std::chrono::steady_clock::now();
  const auto result = query(local_target(unused_port), 500ms);
  // Windows reports a closed loopback port only after its SYN retries, so the
  // budget ends first; either way the page learns that nothing was reached.
  EXPECT_TRUE(result.failure == failure_e::core_unreachable || result.failure == failure_e::timeout)
      << remote_connect::connector_status::describe(result.failure);
  EXPECT_LT(std::chrono::steady_clock::now() - started, 700ms);
  const auto absent = query(local_target(0));
  EXPECT_EQ(absent.failure, failure_e::core_unreachable);
}

TEST(ConnectorStatusQuery, ReportsAPortalThatClosesWithoutAReply) {
  fake_portal_t portal([](const std::vector<std::uint8_t> &) { return std::vector<std::uint8_t> {}; });
  const auto started = std::chrono::steady_clock::now();
  const auto result = query(local_target(portal.port()), 500ms);
  const auto elapsed = std::chrono::steady_clock::now() - started;
  EXPECT_LT(elapsed, 400ms);
  EXPECT_EQ(result.failure, failure_e::core_unreachable);
}

TEST(ConnectorStatusQuery, TimesOutWhenThePortalHoldsTheConnection) {
  fake_portal_t portal([](const std::vector<std::uint8_t> &) {
    std::this_thread::sleep_for(1500ms);
    return std::vector<std::uint8_t> {};
  });
  const auto started = std::chrono::steady_clock::now();
  const auto result = query(local_target(portal.port()), 500ms);
  const auto elapsed = std::chrono::steady_clock::now() - started;
  EXPECT_EQ(result.failure, failure_e::timeout);
  EXPECT_GE(elapsed, 450ms);
  EXPECT_LT(elapsed, 1400ms);
}

TEST(ConnectorStatusQuery, ReportsRpcErrorsAndGarbageReplies) {
  fake_portal_t denied([](const std::vector<std::uint8_t> &) {
    return wire::frame(wire::piece(wire::rpc_error(3), 1, 0));
  });
  const auto result = query(local_target(denied.port()), 2s);
  EXPECT_EQ(result.failure, failure_e::rpc_error);
  EXPECT_EQ(result.rpc_error_kind, 3u);

  fake_portal_t garbage([](const std::vector<std::uint8_t> &) {
    return wire::frame(std::vector<std::uint8_t> {0xff, 0xff, 0xff});
  });
  EXPECT_EQ(query(local_target(garbage.port()), 2s).failure, failure_e::protocol);

  fake_portal_t wrong_type([](const std::vector<std::uint8_t> &) {
    return wire::frame(wire::piece(wire::list({}), 1, 0), 8);
  });
  EXPECT_EQ(query(local_target(wrong_type.port()), 2s).failure, failure_e::protocol);
}
