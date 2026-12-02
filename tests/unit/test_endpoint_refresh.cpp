#include "src/endpoint_refresh.h"
#include <gtest/gtest.h>

using namespace std::chrono_literals;

namespace {
  class EndpointRefresh: public testing::Test {
  protected:
    using protocol = stream::endpoint_refresh_t;
    const boost::asio::ip::address address = boost::asio::ip::make_address("10.11.10.40");
    const std::string id = "0123456789abcdef";
    crypto::aes_t ri = crypto::aes_t(16, 0x11);
    std::array<unsigned char, 32> key {};
    protocol server { address, LI_ER_VIDEO, id, ri };
    protocol::clock::time_point now = protocol::clock::time_point {} + 10s;
    protocol::endpoint_t old_peer { address, 40000 }, new_peer { address, 40001 };
    const protocol::endpoint_t udp_peer { boost::asio::ip::make_address("10.11.10.60"), 40000 };

    void SetUp() override {
      ASSERT_TRUE(server.ready());
      ASSERT_TRUE(LiErDeriveKey(ri.data(), reinterpret_cast<const unsigned char *>(id.data()), key.data()));
    }

    protocol::packet_t packet(uint8_t type, uint64_t sequence, const unsigned char *nonce = nullptr, uint8_t stream = LI_ER_VIDEO) {
      protocol::packet_t result {};
      EXPECT_TRUE(LiErEncode(result.data(), type, stream,
        reinterpret_cast<const unsigned char *>(id.data()), key.data(), sequence, nonce));
      return result;
    }

    std::optional<protocol::packet_t> send(const protocol::packet_t &request, const protocol::endpoint_t &peer) {
      return server.receive(request.data(), request.size(), peer, now);
    }

    LI_ER_MESSAGE decode(const protocol::packet_t &response, uint8_t stream = LI_ER_VIDEO) {
      LI_ER_MESSAGE result {};
      EXPECT_TRUE(LiErDecode(response.data(), response.size(), stream,
        reinterpret_cast<const unsigned char *>(id.data()), key.data(), &result));
      return result;
    }

    void connect() {
      auto challenge = send(packet(LI_ER_PROBE, 1), old_peer);
      ASSERT_TRUE(challenge);
      auto message = decode(*challenge);
      ASSERT_EQ(message.type, LI_ER_CHALLENGE);
      ASSERT_EQ(server.port(), old_peer.port());
    }
  };
}

TEST_F(EndpointRefresh, ValidProbeConfirmsTheCandidatePortImmediately) {
  connect();
  now += 500ms;
  auto challenge = send(packet(LI_ER_PROBE, 2), new_peer);
  ASSERT_TRUE(challenge);
  auto message = decode(*challenge);
  EXPECT_EQ(message.type, LI_ER_CHALLENGE);
  EXPECT_EQ(server.port(), new_peer.port());
  auto response = packet(LI_ER_RESPONSE, message.sequence, message.nonce);
  EXPECT_FALSE(send(response, old_peer));
  EXPECT_FALSE(send(response, { boost::asio::ip::make_address("127.0.0.2"), new_peer.port() }));
  auto tampered = response;
  tampered.back() ^= 1;
  EXPECT_FALSE(send(tampered, new_peer));
  EXPECT_TRUE(send(response, new_peer));
  EXPECT_EQ(server.port(), new_peer.port());
  EXPECT_FALSE(send(packet(LI_ER_PROBE, 2), old_peer));
}

TEST_F(EndpointRefresh, StaleResponseDoesNotMoveTheConfirmedEndpoint) {
  connect();
  now += 500ms;
  auto challenge = send(packet(LI_ER_PROBE, 2), new_peer);
  ASSERT_TRUE(challenge);
  EXPECT_EQ(server.port(), new_peer.port());
  auto message = decode(*challenge);
  now += 2001ms;
  EXPECT_FALSE(send(packet(LI_ER_RESPONSE, message.sequence, message.nonce), new_peer));
  EXPECT_EQ(server.port(), new_peer.port());
  auto fresh = send(packet(LI_ER_PROBE, 3), old_peer);
  ASSERT_TRUE(fresh);
  EXPECT_EQ(server.port(), old_peer.port());
}

TEST_F(EndpointRefresh, LostCommitAckCanBeRecoveredWithoutAnotherMigration) {
  connect();
  now += 500ms;
  auto challenge = send(packet(LI_ER_PROBE, 2), new_peer);
  ASSERT_TRUE(challenge);
  auto message = decode(*challenge);
  ASSERT_TRUE(send(packet(LI_ER_RESPONSE, message.sequence, message.nonce), new_peer));
  // Drop that ACK; the next PROBE must repeat proof of the committed nonce.
  now += 500ms;
  auto ack = send(packet(LI_ER_PROBE, 3), new_peer);
  ASSERT_TRUE(ack);
  auto confirmation = decode(*ack);
  EXPECT_EQ(confirmation.type, LI_ER_ACK);
  EXPECT_EQ(confirmation.sequence, 3U);
  EXPECT_EQ(std::memcmp(confirmation.nonce, message.nonce, LI_ER_NONCE_SIZE), 0);
  EXPECT_EQ(server.port(), new_peer.port());
}

TEST_F(EndpointRefresh, CountsProbeSequenceGapsWithoutEstimatingUdpLoss) {
  connect();
  now += 500ms;

  ASSERT_TRUE(send(packet(LI_ER_PROBE, 4), old_peer));
  const auto stats = server.stats();
  EXPECT_EQ(stats.valid_probes, 2U);
  EXPECT_EQ(stats.probe_sequence_gaps, 2U);
}

TEST_F(EndpointRefresh, RejectsOtherSessionsStreamsAndUnvalidatedInitialTraffic) {
  auto request = packet(LI_ER_PROBE, 1);
  auto wrong = request;
  wrong[8] ^= 1;
  EXPECT_FALSE(send(wrong, old_peer));
  EXPECT_FALSE(server.receive("PING", 4, old_peer, now));
  EXPECT_TRUE(LiErEncode(wrong.data(), LI_ER_PROBE, LI_ER_AUDIO,
    reinterpret_cast<const unsigned char *>(id.data()), key.data(), 1, nullptr));
  EXPECT_FALSE(send(wrong, old_peer));
  EXPECT_FALSE(send(request, { address, 0 }));
  EXPECT_EQ(server.port(), 0);
  auto initial_challenge = send(request, old_peer);
  ASSERT_TRUE(initial_challenge);
  const auto initial_message = decode(*initial_challenge);
  EXPECT_EQ(server.port(), old_peer.port());
  now += 10ms;
  EXPECT_FALSE(send(packet(LI_ER_PROBE, 2), new_peer)); // Challenge rate limit.
  EXPECT_EQ(server.port(), new_peer.port());
  EXPECT_FALSE(send(packet(LI_ER_RESPONSE, initial_message.sequence, initial_message.nonce), old_peer));
  EXPECT_EQ(server.port(), new_peer.port());
}

TEST_F(EndpointRefresh, AuthenticatedProbeFloodCannotProduceAnAckForEveryPacket) {
  connect();
  for (uint64_t sequence = 2; sequence < 102; sequence++) {
    EXPECT_FALSE(send(packet(LI_ER_PROBE, sequence), old_peer));
  }
  now += 250ms;
  EXPECT_TRUE(send(packet(LI_ER_PROBE, 102), old_peer));
  EXPECT_FALSE(send(packet(LI_ER_PROBE, 103), old_peer));
}

TEST_F(EndpointRefresh, RejectsInvalidSessionAndKeyLengths) {
  protocol invalid_session { address, LI_ER_VIDEO, "short", ri };
  EXPECT_FALSE(invalid_session.ready());

  crypto::aes_t invalid_ri { LI_ER_RI_KEY_SIZE - 1, 0x11 };
  protocol invalid_key { address, LI_ER_VIDEO, id, invalid_ri };
  EXPECT_FALSE(invalid_key.ready());

  auto request = packet(LI_ER_PROBE, 1);
  EXPECT_FALSE(invalid_key.receive(request.data(), request.size(), old_peer, now));
}

TEST_F(EndpointRefresh, CrossIpRequiresAnAuthenticatedResponseFromTheExactCandidate) {
  auto probe = packet(LI_ER_PROBE, 1);
  probe.back() ^= 1;
  EXPECT_FALSE(send(probe, udp_peer));
  EXPECT_EQ(server.stats().challenges_generated, 0u);
  auto challenge = send(packet(LI_ER_PROBE, 1), udp_peer);
  ASSERT_TRUE(challenge);
  auto message = decode(*challenge);
  ASSERT_EQ(message.type, LI_ER_CHALLENGE);
  auto response = packet(LI_ER_RESPONSE, message.sequence, message.nonce);

  EXPECT_FALSE(send(response, old_peer)); // Same port, RTSP IP.
  EXPECT_FALSE(send(response, { udp_peer.address(), new_peer.port() }));
  EXPECT_FALSE(send(packet(LI_ER_RESPONSE, message.sequence + 1, message.nonce), udp_peer));
  EXPECT_FALSE(send(packet(LI_ER_RESPONSE, message.sequence, message.nonce, LI_ER_AUDIO), udp_peer));
  auto wrong = response;
  wrong.back() ^= 1;
  EXPECT_FALSE(send(wrong, udp_peer));
  const std::string other_id = "fedcba9876543210";
  ASSERT_TRUE(LiErEncode(wrong.data(), LI_ER_RESPONSE, LI_ER_VIDEO,
    reinterpret_cast<const unsigned char *>(other_id.data()), key.data(), message.sequence, message.nonce));
  EXPECT_FALSE(send(wrong, udp_peer));
  message.nonce[0] ^= 1;
  EXPECT_FALSE(send(packet(LI_ER_RESPONSE, message.sequence, message.nonce), udp_peer));
  EXPECT_FALSE(server.confirmed_endpoint());
  EXPECT_EQ(server.port(), 0);

  auto ack = send(response, udp_peer);
  ASSERT_TRUE(ack);
  EXPECT_EQ(decode(*ack).type, LI_ER_ACK);
  EXPECT_EQ(server.confirmed_endpoint(), udp_peer);
  EXPECT_FALSE(send(response, udp_peer));
  now += 500ms;
  EXPECT_FALSE(send(packet(LI_ER_PROBE, 2), new_peer)); // No migration back to RTSP IP.
  EXPECT_EQ(server.confirmed_endpoint(), udp_peer);
  const protocol::endpoint_t rebound { udp_peer.address(), new_peer.port() };
  EXPECT_TRUE(send(packet(LI_ER_PROBE, 2), rebound));
  EXPECT_EQ(server.confirmed_endpoint(), rebound);
  EXPECT_FALSE(send(response, udp_peer));
  EXPECT_EQ(server.confirmed_endpoint(), rebound);
  EXPECT_EQ(server.stats().port_changes, 1u);
}

TEST_F(EndpointRefresh, RetriesLostChallengeAndResponseWithoutStarvingAnInFlightResponse) {
  auto first = send(packet(LI_ER_PROBE, 1), udp_peer); // Lost challenge.
  ASSERT_TRUE(first);
  now += 100ms;
  EXPECT_FALSE(send(packet(LI_ER_PROBE, 2), udp_peer));
  now += 400ms;
  auto retry = send(packet(LI_ER_PROBE, 3), udp_peer);
  ASSERT_EQ(retry, first);
  auto message = decode(*retry);
  auto response = packet(LI_ER_RESPONSE, message.sequence, message.nonce); // First response lost.
  now += 500ms;
  EXPECT_EQ(send(packet(LI_ER_PROBE, 4), udp_peer), first);
  EXPECT_FALSE(server.confirmed_endpoint());
  now += 100ms;
  EXPECT_TRUE(send(response, udp_peer));
  EXPECT_EQ(server.confirmed_endpoint(), udp_peer);
}

TEST_F(EndpointRefresh, RepeatedProbesDoNotExtendExpiryAndSupersededChallengesCannotBind) {
  auto first = send(packet(LI_ER_PROBE, 1), udp_peer);
  ASSERT_TRUE(first);
  auto message = decode(*first);
  auto expired = packet(LI_ER_RESPONSE, message.sequence, message.nonce);
  now += 1500ms;
  EXPECT_EQ(send(packet(LI_ER_PROBE, 2), udp_peer), first);
  now += 500ms;
  EXPECT_FALSE(send(expired, udp_peer));
  auto fresh = send(packet(LI_ER_PROBE, 3), udp_peer);
  ASSERT_TRUE(fresh);
  EXPECT_FALSE(send(expired, udp_peer));
  message = decode(*fresh);
  EXPECT_EQ(message.sequence, 3u);
  auto superseded = packet(LI_ER_RESPONSE, message.sequence, message.nonce);
  now += 500ms;
  const protocol::endpoint_t other { udp_peer.address(), new_peer.port() };
  auto replacement = send(packet(LI_ER_PROBE, 4), other);
  ASSERT_TRUE(replacement);
  EXPECT_FALSE(send(superseded, udp_peer));
  EXPECT_FALSE(send(superseded, other));
  EXPECT_FALSE(server.confirmed_endpoint());
  message = decode(*replacement);
  EXPECT_TRUE(send(packet(LI_ER_RESPONSE, message.sequence, message.nonce), other));
  EXPECT_EQ(server.confirmed_endpoint(), other);
}

TEST_F(EndpointRefresh, RtspPeerCanBindImmediatelyWhileAnotherAddressIsPending) {
  auto challenge = send(packet(LI_ER_PROBE, 1), udp_peer);
  ASSERT_TRUE(challenge);
  auto message = decode(*challenge);
  EXPECT_FALSE(server.confirmed_endpoint());
  now += 10ms;
  EXPECT_FALSE(send(packet(LI_ER_PROBE, 2), old_peer)); // Optional challenge rate limited.
  EXPECT_EQ(server.confirmed_endpoint(), old_peer);
  EXPECT_FALSE(server.has_unconfirmed_cross_ip_probe());
  EXPECT_FALSE(send(packet(LI_ER_RESPONSE, message.sequence, message.nonce), udp_peer));
  EXPECT_EQ(server.confirmed_endpoint(), old_peer);
}

TEST_F(EndpointRefresh, UnconfirmedCrossIpProbeIsReportedEvenWhenNoChallengeIsPending) {
  auto invalid = packet(LI_ER_PROBE, 1);
  invalid.back() ^= 1;
  EXPECT_FALSE(send(invalid, udp_peer));
  EXPECT_FALSE(server.has_unconfirmed_cross_ip_probe());

  auto challenge = send(packet(LI_ER_PROBE, 1), udp_peer);
  ASSERT_TRUE(challenge);
  const auto message = decode(*challenge);
  now += 100ms;
  const protocol::endpoint_t replacement { udp_peer.address(), new_peer.port() };
  EXPECT_FALSE(send(packet(LI_ER_PROBE, 2), replacement)); // Superseded, replacement rate limited.
  EXPECT_FALSE(send(packet(LI_ER_RESPONSE, message.sequence, message.nonce), udp_peer));
  EXPECT_FALSE(server.confirmed_endpoint());
  EXPECT_TRUE(server.has_unconfirmed_cross_ip_probe());
}

TEST_F(EndpointRefresh, OnlyVerifiedCrossIpTrafficUsesTheMediaSocketRoute) {
  const auto control_source = boost::asio::ip::make_address("192.0.2.1");
  EXPECT_EQ(stream::media_source_address(std::nullopt, udp_peer.address(), control_source), control_source);
  EXPECT_EQ(stream::media_source_address(address, old_peer.address(), control_source), control_source);

  auto challenge = send(packet(LI_ER_PROBE, 1), udp_peer);
  ASSERT_TRUE(challenge);
  ASSERT_FALSE(server.confirmed_endpoint());
  const auto message = decode(*challenge);
  ASSERT_TRUE(send(packet(LI_ER_RESPONSE, message.sequence, message.nonce), udp_peer));
  ASSERT_EQ(server.confirmed_endpoint(), udp_peer);
  EXPECT_FALSE(server.has_unconfirmed_cross_ip_probe());
  EXPECT_TRUE(stream::media_source_address(address, server.confirmed_endpoint()->address(), control_source).is_unspecified());

  now += 500ms;
  const protocol::endpoint_t rebound { udp_peer.address(), new_peer.port() };
  ASSERT_TRUE(send(packet(LI_ER_PROBE, 2), rebound));
  ASSERT_EQ(server.confirmed_endpoint(), rebound);
  EXPECT_TRUE(stream::media_source_address(address, server.confirmed_endpoint()->address(), control_source).is_unspecified());
}
