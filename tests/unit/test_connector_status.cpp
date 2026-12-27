#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include "src/remote_connect/connector_status.h"

namespace {
  using remote_connect::connector_status::load;

  const std::vector<std::string> bound_peers { "tcp://node.example:11010", "udp://node.example:11010", "udp://missing.example:11010" };

  class ConnectorStatusTest : public ::testing::Test {
  protected:
    void
    SetUp() override {
      const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
      directory_ = std::filesystem::temp_directory_path() / ("sunshine-connector-status-" + std::to_string(stamp) + "-" + std::to_string(++sequence_));
      std::filesystem::create_directories(directory_);
      path_ = directory_ / "connectors.json";
    }

    void
    TearDown() override {
      std::error_code ignored;
      std::filesystem::remove_all(directory_, ignored);
    }

    void
    write(const std::string &contents) {
      std::ofstream out(path_, std::ios::binary | std::ios::trunc);
      out << contents;
    }

    std::filesystem::path directory_;
    std::filesystem::path path_;
    inline static std::atomic<unsigned long long> sequence_ = 0;
  };
}  // namespace

TEST_F(ConnectorStatusTest, BoundPeersAreReportedInTheBoundOrderWithoutTheTrailingSlash) {
  write(R"({"updated_at":1735320000,"connectors":[
    {"url":"udp://NODE.example:11010/","status":"connected","error":null},
    {"url":"tcp://node.example:11010/","status":"disconnected","error":"handshake_closed"},
    {"url":"udp://other.example:11010/","status":"connecting","error":null}
  ]})");

  const auto snapshot = load(path_, bound_peers);

  ASSERT_TRUE(snapshot);
  ASSERT_EQ(snapshot->peers.size(), 3u);
  EXPECT_EQ(snapshot->peers[0].peer, "tcp://node.example:11010");
  EXPECT_EQ(snapshot->peers[0].state, "disconnected");
  ASSERT_TRUE(snapshot->peers[0].error.has_value());
  EXPECT_EQ(*snapshot->peers[0].error, "handshake_closed");
  EXPECT_EQ(snapshot->peers[1].peer, "udp://node.example:11010");
  EXPECT_EQ(snapshot->peers[1].state, "connected");
  EXPECT_FALSE(snapshot->peers[1].error.has_value());
  EXPECT_EQ(snapshot->peers[2].peer, "udp://missing.example:11010");
  EXPECT_EQ(snapshot->peers[2].state, "unknown");
  EXPECT_FALSE(snapshot->peers[2].error.has_value());
}

TEST_F(ConnectorStatusTest, AMissingFileIsNotASnapshot) {
  EXPECT_FALSE(load(path_, bound_peers));

  // Nor is a directory where the file should be.
  std::filesystem::create_directories(path_);
  EXPECT_FALSE(load(path_, bound_peers));
}

TEST_F(ConnectorStatusTest, AFileThatIsNotShapedLikeAStatusFileIsNotASnapshot) {
  for (const auto *contents : {
         "{ not json",
         "[]",
         R"({"updated_at":1735320000})",
         R"({"updated_at":1735320000,"connectors":{}})",
         R"({"updated_at":1735320000,"connectors":[{"url":"udp://node.example:11010/"}]})",
         R"({"updated_at":1735320000,"connectors":[{"url":"udp://node.example:11010/","status":"connected"}]})",
         R"({"updated_at":1735320000,"connectors":[{"url":"udp://node.example:11010/","status":"connected","error":7}]})",
         R"({"updated_at":1735320000,"connectors":["udp://node.example:11010/"]})",
       }) {
    SCOPED_TRACE(contents);
    write(contents);
    EXPECT_FALSE(load(path_, bound_peers));
  }
}

TEST_F(ConnectorStatusTest, AFileLargerThan64KiBIsNotASnapshot) {
  const std::string document = R"({"updated_at":1735320000,"connectors":[]})";
  // Exactly the limit is still read.
  write(document + std::string(64 * 1024 - document.size(), ' '));
  EXPECT_TRUE(load(path_, bound_peers));

  write(document + std::string(64 * 1024 - document.size() + 1, ' '));
  EXPECT_FALSE(load(path_, bound_peers));
}

TEST_F(ConnectorStatusTest, AStateThisHostDoesNotKnowIsUnknown) {
  write(R"({"updated_at":1735320000,"connectors":[{"url":"udp://node.example:11010/","status":"paused","error":null}]})");

  const auto snapshot = load(path_, { "udp://node.example:11010" });

  ASSERT_TRUE(snapshot);
  ASSERT_EQ(snapshot->peers.size(), 1u);
  EXPECT_EQ(snapshot->peers[0].state, "unknown");
  EXPECT_FALSE(snapshot->peers[0].error.has_value());
}

TEST_F(ConnectorStatusTest, ABoundPeerTheFileDoesNotDescribeIsUnknownAndOtherEntriesAreIgnored) {
  write(R"({"updated_at":1735320000,"connectors":[
    {"url":"udp://other.example:11010/","status":"connected","error":null},
    {"url":"https://node.example/","status":"connected","error":null}
  ]})");

  const auto snapshot = load(path_, { "udp://node.example:11010" });

  ASSERT_TRUE(snapshot);
  ASSERT_EQ(snapshot->peers.size(), 1u);
  EXPECT_EQ(snapshot->peers[0].peer, "udp://node.example:11010");
  EXPECT_EQ(snapshot->peers[0].state, "unknown");
  EXPECT_FALSE(snapshot->peers[0].error.has_value());

  // With nothing bound nothing is reported, and the core is still known.
  const auto empty = load(path_, {});
  ASSERT_TRUE(empty);
  EXPECT_TRUE(empty->peers.empty());
}

TEST_F(ConnectorStatusTest, TheErrorIsAbsentWhenNullOrMissingAndOtherwiseReturnedAsWritten) {
  write(R"({"updated_at":1735320000,"connectors":[
    {"url":"udp://node.example:11010/","status":"disconnected","error":null},
    {"url":"tcp://node.example:11010/","status":"disconnected"},
    {"url":"udp://missing.example:11010/","status":"disconnected","error":"timeout"}
  ]})");

  const auto snapshot = load(path_, bound_peers);

  ASSERT_TRUE(snapshot);
  ASSERT_EQ(snapshot->peers.size(), 3u);
  EXPECT_FALSE(snapshot->peers[0].error.has_value());
  EXPECT_FALSE(snapshot->peers[1].error.has_value());
  ASSERT_TRUE(snapshot->peers[2].error.has_value());
  EXPECT_EQ(*snapshot->peers[2].error, "timeout");
}
