#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "src/remote_connect/connector_status.h"

namespace {
  using remote_connect::connector_status::parse;

  const std::vector<std::string> bound_peers {
    "tcp://node.example:11010", "udp://node.example:11010", "udp://missing.example:11010"
  };
}  // namespace

TEST(ConnectorStatus, MatchesOnlyAppliedPeersInBindingOrder) {
  const auto peers = parse(R"([
    {"url":"udp://NODE.example:11010/","status":"connected","error":null},
    {"url":"tcp://node.example:11010","status":"disconnected","error":"handshake_closed"},
    {"url":"udp://other.example:11010","status":"connecting","error":null}
  ])", bound_peers);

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

TEST(ConnectorStatus, RejectsMalformedOversizedOrAmbiguousReplies) {
  for (const auto *reply : {
         "{ not json", "null", "{}", "[1]",
         R"([{"url":"udp://node.example:11010"}])",
         R"([{"url":true,"status":"connected"}])",
         R"([{"url":"udp://node.example:11010","status":"connected","error":7}])",
         R"([{"url":"udp://node.example:11010","status":"connected"},
             {"url":"udp://NODE.example:11010/","status":"disconnected"}])",
       }) {
    EXPECT_FALSE(parse(reply, bound_peers)) << reply;
  }
  EXPECT_FALSE(parse("[]" + std::string(4095, ' '), bound_peers));
}

TEST(ConnectorStatus, ExposesOnlyKnownFailureCodesForFailedAndRetryingPeers) {
  const auto peers = parse(R"([
    {"url":"udp://node.example:11010","status":"connecting","error":"timeout"},
    {"url":"tcp://node.example:11010","status":"disconnected","error":"internal details"},
    {"url":"udp://missing.example:11010","status":"connected","error":"refused"}
  ])", bound_peers);
  ASSERT_TRUE(peers);
  EXPECT_FALSE(peers->at(0).error);
  EXPECT_EQ(peers->at(1).error, "timeout");
  EXPECT_FALSE(peers->at(2).error);
}

TEST(ConnectorStatus, AllowsMissingOrNullErrorsAndUnknownStates) {
  const auto peers = parse(R"([
    {"url":"tcp://node.example:11010","status":"disconnected"},
    {"url":"udp://node.example:11010","status":"connecting","error":null},
    {"url":"udp://missing.example:11010","status":"other","error":"refused"}
  ])", bound_peers);
  ASSERT_TRUE(peers);
  EXPECT_EQ(peers->at(0).state, "disconnected");
  EXPECT_EQ(peers->at(1).state, "connecting");
  EXPECT_EQ(peers->at(2).state, "unknown");
  for (const auto &peer : *peers) {
    EXPECT_FALSE(peer.error);
  }
}
