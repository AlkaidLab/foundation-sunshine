/**
 * @file tests/tools/test_dsu_server.cpp
 * @brief Loopback tests for the production DSU listener and subscription handling.
 */
#include "src/platform/windows/dsu_server.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <memory>
#include <span>
#include <vector>

#include <boost/crc.hpp>
#include <gtest/gtest.h>

#include "src/logging_severity.h"

boost::log::sources::severity_logger<int> debug(1);
boost::log::sources::severity_logger<int> info(2);
boost::log::sources::severity_logger<int> warning(3);

namespace {
  using namespace std::chrono_literals;
  namespace asio = boost::asio;
  using asio::ip::udp;
  using platf::dsu_server_t;

  constexpr uint32_t info_message = 0x100001;
  constexpr uint32_t data_message = 0x100002;
  constexpr uint32_t client_id = 0x12345678;
  using bytes_t = std::vector<uint8_t>;

  template <class T>
  void
  store_number(uint8_t *out, T value) {
    std::memcpy(out, &value, sizeof(value));
  }

  template <class T>
  T
  load_number(const uint8_t *in) {
    T value;
    std::memcpy(&value, in, sizeof(value));
    return value;
  }

  uint32_t
  crc(std::span<const uint8_t> packet) {
    boost::crc_32_type checksum;
    checksum.process_bytes(packet.data(), packet.size());
    return checksum.checksum();
  }

  bytes_t
  request(uint32_t type, std::span<const uint8_t> payload, uint32_t id = client_id) {
    bytes_t packet(20 + payload.size());
    std::copy_n("DSUC", 4, packet.data());
    store_number<uint16_t>(packet.data() + 4, 1001);
    store_number<uint16_t>(packet.data() + 6, static_cast<uint16_t>(4 + payload.size()));
    store_number<uint32_t>(packet.data() + 12, id);
    store_number<uint32_t>(packet.data() + 16, type);
    std::ranges::copy(payload, packet.begin() + 20);
    store_number<uint32_t>(packet.data() + 8, crc(packet));
    return packet;
  }

  void
  expect_reply(const bytes_t &packet, uint32_t type, uint32_t id = client_id) {
    ASSERT_GE(packet.size(), 20u);
    EXPECT_EQ(load_number<uint32_t>(packet.data()), 0x53555344u);
    EXPECT_EQ(load_number<uint16_t>(packet.data() + 4), 1001);
    EXPECT_EQ(load_number<uint16_t>(packet.data() + 6), packet.size() - sizeof(platf::dsu_header));
    EXPECT_EQ(load_number<uint32_t>(packet.data() + 12), id);
    EXPECT_EQ(load_number<uint32_t>(packet.data() + 16), type);
    auto zeroed = packet;
    store_number<uint32_t>(zeroed.data() + 8, 0);
    EXPECT_EQ(load_number<uint32_t>(packet.data() + 8), crc(zeroed));
  }

  class peer_t {
  public:
    explicit peer_t(const udp::endpoint &server) {
      socket_.bind({ asio::ip::address_v4::loopback(), 0 });
      socket_.connect(server);
    }

    void
    send(const bytes_t &packet) {
      ASSERT_EQ(socket_.send(asio::buffer(packet)), packet.size());
    }

    bytes_t
    info(uint8_t slot) {
      send(request(info_message, std::array<uint8_t, 5> { 1, 0, 0, 0, slot }));
      return read();
    }

    void
    subscribe(uint8_t flags, uint8_t slot, uint32_t id = client_id) {
      const std::array<uint8_t, 8> payload { flags, slot };
      send(request(data_message, payload, id));
    }

    bytes_t
    read(std::chrono::milliseconds timeout = 2s) {
      bytes_t packet(128);
      size_t received = 0;
      socket_.async_receive(asio::buffer(packet), [&](const boost::system::error_code &ec, size_t size) {
        if (!ec) received = size;
      });
      io_.restart();
      io_.run_for(timeout);
      if (!io_.stopped()) {
        socket_.cancel();
        io_.run();
      }
      packet.resize(received);
      return packet;
    }

    // The reply establishes that earlier requests from this socket were dispatched.
    void
    sync() {
      send(request(info_message, std::array<uint8_t, 5> { 1, 0, 0, 0, 0 }));
      ASSERT_EQ(read().size(), sizeof(platf::dsu_info_response));
    }

  private:
    asio::io_context io_;
    udp::socket socket_ { io_, udp::v4() };
  };

  class DsuServer: public testing::Test {
  protected:
    void
    SetUp() override {
      ASSERT_EQ(server.start(), 0);
      const auto endpoint = server.local_endpoint();
      ASSERT_TRUE(endpoint);
      address = *endpoint;
    }

    dsu_server_t server { 0 };
    udp::endpoint address;
  };
}  // namespace

TEST_F(DsuServer, BindsOnlyIpv4LoopbackAndReleasesThePort) {
  EXPECT_EQ(address.address(), asio::ip::address_v4::loopback());
  dsu_server_t same_port { address.port() };
  EXPECT_NE(same_port.start(), 0);
  EXPECT_FALSE(same_port.local_endpoint());

  server.stop();
  EXPECT_FALSE(server.local_endpoint());
  ASSERT_EQ(same_port.start(), 0);
  ASSERT_TRUE(same_port.local_endpoint());
  EXPECT_EQ(*same_port.local_endpoint(), address);
}

TEST_F(DsuServer, ReturnsOneInfoReplyPerRequestedSlot) {
  peer_t peer { address };
  peer.send(request(info_message, std::array<uint8_t, 6> { 2, 0, 0, 0, 0, 2 }));
  for (uint8_t slot : { 0, 2 }) {
    const auto reply = peer.read();
    ASSERT_EQ(reply.size(), sizeof(platf::dsu_info_response));
    expect_reply(reply, info_message);
    EXPECT_EQ(reply[20], slot);
  }

  // Cemu uses a fixed four-slot buffer for its single-slot query.
  peer.send(request(info_message, std::array<uint8_t, 8> { 1, 0, 0, 0, 2, 0, 0, 0 }));
  const auto padded_reply = peer.read();
  ASSERT_EQ(padded_reply.size(), sizeof(platf::dsu_info_response));
  EXPECT_EQ(padded_reply[20], 2);
  EXPECT_TRUE(peer.read(50ms).empty());
  EXPECT_EQ(server.get_client_count(), 0u);
}

TEST_F(DsuServer, RejectsServerDirectionEvenWithValidCrc) {
  peer_t peer { address };
  auto wrong_sender = request(data_message, std::array<uint8_t, 8> {});
  wrong_sender[3] = 'S';
  store_number<uint32_t>(wrong_sender.data() + 8, 0);
  store_number<uint32_t>(wrong_sender.data() + 8, crc(wrong_sender));
  peer.send(wrong_sender);
  peer.sync();
  EXPECT_EQ(server.get_client_count(), 0u);
}

TEST_F(DsuServer, RejectsInvalidCrcWithClientDirection) {
  peer_t peer { address };
  auto bad_crc = request(data_message, std::array<uint8_t, 8> {});
  bad_crc[8] ^= 1;
  peer.send(bad_crc);
  peer.sync();
  EXPECT_EQ(server.get_client_count(), 0u);
}

TEST_F(DsuServer, RejectsTruncatedRequest) {
  peer_t peer { address };
  auto incomplete = request(data_message, std::array<uint8_t, 8> {});
  incomplete.pop_back();
  peer.send(incomplete);
  peer.sync();
  EXPECT_EQ(server.get_client_count(), 0u);
}

TEST_F(DsuServer, RejectsSubscriptionOutsideAdvertisedSlots) {
  peer_t peer { address };
  peer.subscribe(1, 4);
  peer.sync();
  EXPECT_EQ(server.get_client_count(), 0u);
}

TEST_F(DsuServer, KeepsMultipleSlotsAndForwardsZeroMotionSamples) {
  peer_t peer { address };
  peer.subscribe(1, 0);
  peer.subscribe(1, 2);
  peer.sync();
  ASSERT_EQ(server.get_client_count(), 1u);

  const auto gyro = dsu_server_t::motion_type_e::gyroscope;
  server.send_motion_data(1, gyro, 9, 8, 7);
  server.send_motion_data(0, gyro, 3, 4, 5);
  server.send_motion_data(2, gyro, 3, 4, 5);
  server.send_motion_data(0, gyro, 0, 0, 0);

  constexpr std::array<uint8_t, 3> slots { 0, 2, 0 };
  for (size_t i = 0; i < slots.size(); ++i) {
    const auto reply = peer.read();
    ASSERT_EQ(reply.size(), sizeof(platf::dsu_data_packet));
    expect_reply(reply, data_message);
    EXPECT_EQ(reply[20], slots[i]);
    platf::dsu_data_packet packet {};
    std::memcpy(&packet, reply.data(), sizeof(packet));
    EXPECT_EQ(uint32_t(packet.packet_id), i + 1);
    const bool was_zero = i == 2;
    EXPECT_FLOAT_EQ(float(packet.motion.gyroscope_pitch), was_zero ? 0.0f : 3.0f);
    EXPECT_FLOAT_EQ(float(packet.motion.gyroscope_yaw), was_zero ? 0.0f : -4.0f);
    EXPECT_FLOAT_EQ(float(packet.motion.gyroscope_roll), was_zero ? 0.0f : 5.0f);
  }
  EXPECT_TRUE(peer.read(50ms).empty());
}

TEST_F(DsuServer, ANewClientOnTheSameSocketDoesNotInheritOldSlots) {
  peer_t peer { address };
  peer.subscribe(1, 0);
  peer.subscribe(1, 1, client_id + 1);
  peer.sync();

  server.send_motion_data(0, dsu_server_t::motion_type_e::accelerometer, 1, 2, 3);
  server.send_motion_data(1, dsu_server_t::motion_type_e::accelerometer, 1, 2, 3);
  const auto reply = peer.read();
  ASSERT_EQ(reply.size(), sizeof(platf::dsu_data_packet));
  expect_reply(reply, data_message, client_id + 1);
  EXPECT_EQ(reply[20], 1);
  EXPECT_TRUE(peer.read(50ms).empty());
}

TEST_F(DsuServer, MacSubscriptionFollowsOnlyTheAdvertisedController) {
  peer_t peer { address };
  const auto gyro = dsu_server_t::motion_type_e::gyroscope;
  server.send_motion_data(4, gyro, 1, 2, 3);
  server.send_motion_data(2, gyro, 4, 5, 6);
  const auto target = peer.info(0);
  const auto other = peer.info(2);
  ASSERT_EQ(target.size(), sizeof(platf::dsu_info_response));
  ASSERT_EQ(other.size(), sizeof(platf::dsu_info_response));
  ASSERT_EQ(target[21], 2);
  ASSERT_EQ(other[21], 2);

  const auto mac = std::span(target).subspan(24, 6);
  EXPECT_FALSE(std::ranges::equal(mac, std::span(other).subspan(24, 6)));
  std::array<uint8_t, 8> payload { 2 };
  std::ranges::copy(mac, payload.begin() + 2);
  auto unrelated_mac = payload;
  unrelated_mac[2] ^= 1;
  peer.send(request(data_message, unrelated_mac));
  peer.sync();
  EXPECT_EQ(server.get_client_count(), 0u);

  peer.send(request(data_message, payload));
  peer.sync();
  ASSERT_EQ(server.get_client_count(), 1u);
  peer_t all_slots { address };
  all_slots.subscribe(0, 0);
  all_slots.sync();
  ASSERT_EQ(server.get_client_count(), 2u);
  server.send_motion_data(2, gyro, 1, 2, 3);
  server.send_motion_data(4, gyro, 1, 2, 3);
  const auto reply = peer.read();
  ASSERT_EQ(reply.size(), sizeof(platf::dsu_data_packet));
  expect_reply(reply, data_message);
  EXPECT_EQ(reply[20], 0);
  EXPECT_TRUE(std::ranges::equal(mac, std::span(reply).subspan(24, 6)));
  EXPECT_TRUE(peer.read(50ms).empty());
  for (const uint8_t slot : { 2, 0 }) {
    const auto any_reply = all_slots.read();
    ASSERT_EQ(any_reply.size(), sizeof(platf::dsu_data_packet));
    EXPECT_EQ(any_reply[20], slot);
  }

  server.remove_controller(4);
  const auto released = peer.read();
  ASSERT_EQ(released.size(), sizeof(platf::dsu_data_packet));
  EXPECT_EQ(released[20], 0);
  EXPECT_EQ(released[21], 0);
  EXPECT_EQ(released[31], 0);
  server.send_motion_data(8, gyro, 1, 2, 3);
  EXPECT_TRUE(peer.read(50ms).empty());
}

TEST_F(DsuServer, MacSubscriptionDoesNotFollowAReusedControllerIndex) {
  constexpr uint32_t controller_id = 0;
  constexpr auto gyro = dsu_server_t::motion_type_e::gyroscope;
  peer_t peer { address };
  const auto subscribe_mac = [&peer](std::span<const uint8_t> mac) {
    std::array<uint8_t, 8> payload { 2 };
    std::ranges::copy(mac, payload.begin() + 2);
    peer.send(request(data_message, payload));
    peer.sync();
  };

  server.send_motion_data(controller_id, gyro, 1, 2, 3);
  const auto original = peer.info(0);
  ASSERT_EQ(original.size(), sizeof(platf::dsu_info_response));
  const auto original_mac = std::span(original).subspan(24, 6);
  subscribe_mac(original_mac);

  server.remove_controller(controller_id);
  const auto disconnected = peer.read();
  ASSERT_EQ(disconnected.size(), sizeof(platf::dsu_data_packet));
  EXPECT_EQ(disconnected[31], 0);

  server.send_motion_data(controller_id, gyro, 4, 5, 6);
  const auto replacement = peer.info(0);
  ASSERT_EQ(replacement.size(), sizeof(platf::dsu_info_response));
  const auto replacement_mac = std::span(replacement).subspan(24, 6);
  EXPECT_FALSE(std::ranges::equal(original_mac, replacement_mac));
  EXPECT_EQ(replacement_mac.front() & 0x03, 0x02);

  subscribe_mac(original_mac);
  server.send_motion_data(controller_id, gyro, 7, 8, 9);
  EXPECT_TRUE(peer.read(50ms).empty());

  subscribe_mac(replacement_mac);
  server.send_motion_data(controller_id, gyro, 10, 11, 12);
  const auto reply = peer.read();
  ASSERT_EQ(reply.size(), sizeof(platf::dsu_data_packet));
  expect_reply(reply, data_message);
  EXPECT_EQ(reply[31], 1);
  EXPECT_TRUE(std::ranges::equal(replacement_mac, std::span(reply).subspan(24, 6)));
}

TEST_F(DsuServer, RemapsHighIndicesAndReusesFreedSlotsWithoutStaleMotion) {
  const auto gyro = dsu_server_t::motion_type_e::gyroscope;
  const auto accel = dsu_server_t::motion_type_e::accelerometer;
  peer_t peer { address };
  const auto empty = peer.info(0);
  ASSERT_EQ(empty.size(), sizeof(platf::dsu_info_response));
  EXPECT_EQ(empty[21], 0);

  for (uint32_t controller : { 4, 5, 6, 7 }) {
    server.send_motion_data(controller, gyro, 3, 4, 5);
  }
  const auto first = peer.info(0);
  ASSERT_EQ(first.size(), sizeof(platf::dsu_info_response));
  ASSERT_EQ(first[21], 2);
  peer.subscribe(1, 0);
  peer.sync();
  server.send_motion_data(4, gyro, 3, 4, 5);
  const auto first_sample = peer.read();
  ASSERT_EQ(first_sample.size(), sizeof(platf::dsu_data_packet));
  EXPECT_EQ(first_sample[20], 0);
  EXPECT_TRUE(std::ranges::equal(std::span(first_sample).subspan(24, 6), std::span(first).subspan(24, 6)));

  peer.subscribe(0, 0);
  peer.sync();
  server.send_motion_data(8, gyro, 9, 9, 9);
  EXPECT_TRUE(peer.read(50ms).empty());

  server.remove_controller(4);
  const auto released = peer.read();
  ASSERT_EQ(released.size(), sizeof(platf::dsu_data_packet));
  EXPECT_EQ(released[20], 0);
  EXPECT_EQ(released[31], 0);
  const auto freed = peer.info(0);
  ASSERT_EQ(freed.size(), sizeof(platf::dsu_info_response));
  EXPECT_EQ(freed[21], 0);

  server.send_motion_data(8, accel, 1, 2, 3);
  const auto replacement = peer.read();
  ASSERT_EQ(replacement.size(), sizeof(platf::dsu_data_packet));
  EXPECT_EQ(replacement[20], 0);
  EXPECT_EQ(replacement[31], 1);
  EXPECT_FALSE(std::ranges::equal(std::span(replacement).subspan(24, 6), std::span(first).subspan(24, 6)));
  EXPECT_FLOAT_EQ(load_number<float>(replacement.data() + 88), 0.0f);
  EXPECT_FLOAT_EQ(load_number<float>(replacement.data() + 92), 0.0f);
  EXPECT_FLOAT_EQ(load_number<float>(replacement.data() + 96), 0.0f);
}

TEST_F(DsuServer, MotionOnlyDataHasNeutralSticksAndIndependentClientSequences) {
  peer_t first { address };
  peer_t second { address };
  first.subscribe(0, 0);
  first.sync();
  second.subscribe(0, 0);
  second.sync();
  for (uint32_t seq : { 1, 2 }) {
    server.send_motion_data(0, dsu_server_t::motion_type_e::accelerometer, 1, 2, 3);
    for (auto *peer : { &first, &second }) {
      const auto reply = peer->read();
      ASSERT_EQ(reply.size(), sizeof(platf::dsu_data_packet));
      expect_reply(reply, data_message);
      EXPECT_EQ(load_number<uint32_t>(reply.data() + 32), seq);
      for (size_t i = 40; i < 44; ++i) EXPECT_EQ(reply[i], 128);
    }
  }
}

TEST_F(DsuServer, KeepsExistingClientsAtTheSubscriptionLimit) {
  std::vector<std::unique_ptr<peer_t>> peers;
  for (int i = 0; i < 33; ++i) {
    auto peer = std::make_unique<peer_t>(address);
    peer->subscribe(0, 0);
    peer->sync();
    peers.emplace_back(std::move(peer));
  }
  ASSERT_EQ(server.get_client_count(), 32u);

  server.send_motion_data(0, dsu_server_t::motion_type_e::accelerometer, 1, 2, 3);
  EXPECT_EQ(peers.front()->read().size(), sizeof(platf::dsu_data_packet));
  EXPECT_TRUE(peers.back()->read(50ms).empty());
}

TEST_F(DsuServer, ExpiresInactiveSubscriptions) {
  peer_t peer { address };
  peer.subscribe(0, 0);
  peer.sync();
  ASSERT_EQ(server.get_client_count(), 1u);

  const auto deadline = std::chrono::steady_clock::now() + 23s;
  while (server.get_client_count() != 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(100ms);
  }
  ASSERT_EQ(server.get_client_count(), 0u);
  server.send_motion_data(0, dsu_server_t::motion_type_e::gyroscope, 1, 2, 3);
  EXPECT_TRUE(peer.read(50ms).empty());
  peer.subscribe(0, 0);
  peer.sync();
  EXPECT_EQ(server.get_client_count(), 1u);
}

TEST_F(DsuServer, StopsAndRestartsDuringMotionDelivery) {
  peer_t peer { address };
  peer.subscribe(0, 0);
  peer.sync();

  std::jthread delivery([this](std::stop_token stop) {
    while (!stop.stop_requested()) {
      server.send_motion_data(0, dsu_server_t::motion_type_e::accelerometer, 1, 2, 3);
      std::this_thread::sleep_for(1ms);
    }
  });
  ASSERT_EQ(peer.read().size(), sizeof(platf::dsu_data_packet));
  server.stop();
  EXPECT_EQ(server.get_client_count(), 0u);
  ASSERT_EQ(server.start(), 0);
  EXPECT_EQ(server.get_client_count(), 0u);
}
