/**
 * @file tests/unit/test_rtsp.cpp
 * @brief Tests for launch-ticket lifecycle and RTSP claim routing.
 */

#include <array>
#include <limits>
#include <string>

#include "src/launch_session_manager.h"
#include "src/rtsp.h"

#include "../tests_common.h"

using namespace std::chrono_literals;

namespace {
  std::shared_ptr<rtsp_stream::launch_session_t>
  make_session(std::uint32_t id,
               std::string cert,
               std::string peer,
               const crypto::aes_t *key = nullptr) {
    auto session = std::make_shared<rtsp_stream::launch_session_t>();
    session->id = id;
    session->unique_id = "client-" + std::to_string(id);
    session->client_cert_uuid = std::move(cert);
    session->rtsp_peer_address = std::move(peer);
    if (key) {
      session->gcm_key = *key;
      session->rtsp_cipher.emplace(*key, false);
    }
    return session;
  }
}  // namespace

TEST(LaunchSessionManager, RoutesConcurrentPlaintextClientsAndRejectsCrossAddressClaim) {
  rtsp_stream::launch_session_manager_t manager;
  const auto now = rtsp_stream::launch_session_manager_t::clock_t::now();

  EXPECT_EQ(manager.register_session(make_session(1, "cert-a", "192.0.2.10"), 10s, now),
            rtsp_stream::launch_ticket_register_e::accepted);
  EXPECT_EQ(manager.register_session(make_session(2, "cert-b", "192.0.2.20"), 10s, now),
            rtsp_stream::launch_ticket_register_e::accepted);

  auto first = manager.claim_plaintext("192.0.2.10", now);
  auto second = manager.claim_plaintext("192.0.2.20", now);
  ASSERT_TRUE(first);
  ASSERT_TRUE(second);
  EXPECT_EQ(first->id, 1U);
  EXPECT_EQ(second->id, 2U);

  rtsp_stream::launch_session_manager_t singleton_manager;
  ASSERT_EQ(singleton_manager.register_session(make_session(3, "cert-c", "198.51.100.10"), 10s, now),
            rtsp_stream::launch_ticket_register_e::accepted);
  EXPECT_FALSE(singleton_manager.claim_plaintext({}, now));
  EXPECT_FALSE(singleton_manager.claim_plaintext("198.51.100.20", now));

  auto same_address = singleton_manager.claim_plaintext("198.51.100.10", now);
  ASSERT_TRUE(same_address);
  EXPECT_EQ(same_address->id, 3U);
}

TEST(LaunchSessionManager, ClientRevocationRemovesItsPendingAndClaimedTicketsOnly) {
  rtsp_stream::launch_session_manager_t manager;
  EXPECT_EQ(manager.register_session(make_session(1, "cert-a", "192.0.2.10"), 10s), rtsp_stream::launch_ticket_register_e::accepted);
  EXPECT_EQ(manager.register_session(make_session(2, "cert-b", "192.0.2.20"), 10s), rtsp_stream::launch_ticket_register_e::accepted);
  ASSERT_TRUE(manager.claim_plaintext("192.0.2.10"));
  EXPECT_EQ(manager.erase_client("cert-a"), 1U);
  EXPECT_EQ(manager.erase_client(""), 0U);
  EXPECT_FALSE(manager.claim_plaintext("192.0.2.10"));
  EXPECT_TRUE(manager.claim_plaintext("192.0.2.20"));
}

TEST(LaunchSessionManager, ReplacesPendingRetryButDoesNotReplaceClaimedHandshake) {
  rtsp_stream::launch_session_manager_t manager;
  const auto now = rtsp_stream::launch_session_manager_t::clock_t::now();

  ASSERT_EQ(manager.register_session(make_session(10, "same-cert", "203.0.113.10"), 10s, now),
            rtsp_stream::launch_ticket_register_e::accepted);
  EXPECT_EQ(manager.register_session(make_session(11, "same-cert", "203.0.113.20"), 10s, now),
            rtsp_stream::launch_ticket_register_e::replaced);
  EXPECT_EQ(manager.size(now), 1U);

  auto claimed = manager.claim_plaintext("203.0.113.20", now);
  ASSERT_TRUE(claimed);
  EXPECT_EQ(claimed->id, 11U);
  EXPECT_EQ(manager.register_session(make_session(12, "same-cert", "203.0.113.30"), 10s, now),
            rtsp_stream::launch_ticket_register_e::client_busy);

  EXPECT_TRUE(manager.release(11, 10s, now));
  auto reclaimed = manager.claim_plaintext("203.0.113.20", now);
  ASSERT_TRUE(reclaimed);
  EXPECT_EQ(reclaimed->id, 11U);
  EXPECT_TRUE(manager.activate(11));
  EXPECT_EQ(manager.size(now), 0U);
}

TEST(LaunchSessionManager, EnforcesCapacityAndExpiresTickets) {
  rtsp_stream::launch_session_manager_t manager { 2, 1 };
  const auto now = rtsp_stream::launch_session_manager_t::clock_t::now();

  ASSERT_EQ(manager.register_session(make_session(20, "cert-20", "192.0.2.20"), 1s, now),
            rtsp_stream::launch_ticket_register_e::accepted);
  ASSERT_EQ(manager.register_session(make_session(21, "cert-21", "192.0.2.21"), 1s, now),
            rtsp_stream::launch_ticket_register_e::accepted);
  EXPECT_EQ(manager.register_session(make_session(22, "cert-22", "192.0.2.22"), 1s, now),
            rtsp_stream::launch_ticket_register_e::global_limit);

  EXPECT_EQ(manager.prune(now + 2s), 2U);
  EXPECT_EQ(manager.size(now + 2s), 0U);

  rtsp_stream::launch_session_manager_t legacy_manager { 4, 2 };
  auto legacy = make_session(23, {}, "192.0.2.23");
  legacy->unique_id = "legacy-retry";
  ASSERT_EQ(legacy_manager.register_session(legacy, 10s, now),
            rtsp_stream::launch_ticket_register_e::accepted);
  auto legacy_retry = make_session(24, {}, "192.0.2.23");
  legacy_retry->unique_id = "legacy-retry";
  EXPECT_EQ(legacy_manager.register_session(legacy_retry, 10s, now),
            rtsp_stream::launch_ticket_register_e::replaced);
  auto legacy_claim = legacy_manager.claim_plaintext("192.0.2.23", now);
  ASSERT_TRUE(legacy_claim);
  EXPECT_EQ(legacy_claim->id, 24U);

  rtsp_stream::launch_session_manager_t peer_limited_manager { 4, 2 };
  ASSERT_EQ(peer_limited_manager.register_session(make_session(25, {}, "192.0.2.25"), 10s, now),
            rtsp_stream::launch_ticket_register_e::accepted);
  ASSERT_EQ(peer_limited_manager.register_session(make_session(26, {}, "192.0.2.25"), 10s, now),
            rtsp_stream::launch_ticket_register_e::accepted);
  EXPECT_EQ(peer_limited_manager.register_session(make_session(27, {}, "192.0.2.25"), 10s, now),
            rtsp_stream::launch_ticket_register_e::client_limit);
}

TEST(LaunchSessionManager, PreservesClaimedTicketsPastPendingExpiry) {
  rtsp_stream::launch_session_manager_t manager;
  const auto now = rtsp_stream::launch_session_manager_t::clock_t::now();

  ASSERT_EQ(manager.register_session(make_session(30, "claimed-cert", "192.0.2.30"), 1s, now),
            rtsp_stream::launch_ticket_register_e::accepted);
  ASSERT_EQ(manager.register_session(make_session(31, "pending-cert", "192.0.2.31"), 1s, now),
            rtsp_stream::launch_ticket_register_e::accepted);
  ASSERT_TRUE(manager.claim_plaintext("192.0.2.30", now));

  EXPECT_EQ(manager.prune(now + 2s), 1U);
  EXPECT_EQ(manager.size(now + 2s), 1U);
  EXPECT_EQ(manager.register_session(make_session(32, "claimed-cert", "192.0.2.32"), 1s, now + 2s),
            rtsp_stream::launch_ticket_register_e::client_busy);

  EXPECT_TRUE(manager.release(30, 1s, now + 2s));
  EXPECT_EQ(manager.prune(now + 4s), 1U);
  EXPECT_EQ(manager.size(now + 4s), 0U);
}

TEST(LaunchSessionManager, SupportsOverlappingRtspConnectionsForOneLaunch) {
  rtsp_stream::launch_session_manager_t manager;
  const auto now = rtsp_stream::launch_session_manager_t::clock_t::now();

  ASSERT_EQ(manager.register_session(make_session(33, "multi-rtsp-cert", "192.0.2.33"), 10s, now),
            rtsp_stream::launch_ticket_register_e::accepted);

  auto describe = manager.claim_plaintext("192.0.2.33", now);
  auto announce = manager.claim_plaintext("192.0.2.33", now);
  ASSERT_TRUE(describe);
  ASSERT_TRUE(announce);
  EXPECT_EQ(describe->id, 33U);
  EXPECT_EQ(announce->id, 33U);

  EXPECT_TRUE(manager.release(33, 10s, now));
  EXPECT_EQ(manager.register_session(make_session(34, "multi-rtsp-cert", "192.0.2.34"), 10s, now),
            rtsp_stream::launch_ticket_register_e::client_busy);
  EXPECT_TRUE(manager.release(33, 10s, now));
  EXPECT_EQ(manager.register_session(make_session(34, "multi-rtsp-cert", "192.0.2.34"), 10s, now),
            rtsp_stream::launch_ticket_register_e::replaced);

  rtsp_stream::launch_session_manager_t encrypted_manager;
  const crypto::aes_t key(16, 0x33);
  ASSERT_EQ(encrypted_manager.register_session(make_session(35, "encrypted-cert", "192.0.2.35", &key), 10s, now),
            rtsp_stream::launch_ticket_register_e::accepted);

  constexpr std::string_view plaintext { "OPTIONS rtsp://host RTSP/1.0\r\nCSeq: 1\r\n\r\n" };
  crypto::aes_t iv(12, 0);
  iv[10] = 'C';
  iv[11] = 'R';
  crypto::cipher::gcm_t client_cipher { key, false };
  std::vector<std::uint8_t> tagged_cipher(
    crypto::cipher::round_to_pkcs7_padded(plaintext.size()) + crypto::cipher::tag_size);
  const auto encrypted_size = client_cipher.encrypt(plaintext, tagged_cipher.data(), &iv);
  ASSERT_GT(encrypted_size, 0);
  const auto encrypted_message = std::string_view {
    reinterpret_cast<const char *>(tagged_cipher.data()),
    static_cast<std::size_t>(encrypted_size) + crypto::cipher::tag_size
  };

  auto encrypted_describe = encrypted_manager.claim_encrypted("192.0.2.35", encrypted_message, iv, now);
  auto encrypted_announce = encrypted_manager.claim_encrypted("192.0.2.35", encrypted_message, iv, now);
  ASSERT_TRUE(encrypted_describe);
  ASSERT_TRUE(encrypted_announce);
  EXPECT_EQ(encrypted_describe.session->id, 35U);
  EXPECT_EQ(encrypted_announce.session->id, 35U);

  EXPECT_TRUE(encrypted_manager.release(35, 10s, now));
  EXPECT_EQ(encrypted_manager.register_session(make_session(36, "encrypted-cert", "192.0.2.36", &key), 10s, now),
            rtsp_stream::launch_ticket_register_e::client_busy);
  EXPECT_TRUE(encrypted_manager.release(35, 10s, now));
  EXPECT_EQ(encrypted_manager.register_session(make_session(36, "encrypted-cert", "192.0.2.36", &key), 10s, now),
            rtsp_stream::launch_ticket_register_e::replaced);
}

TEST(LaunchSessionManager, AuthenticatesEncryptedClaimByGcmTagAcrossRouteChanges) {
  rtsp_stream::launch_session_manager_t manager;
  const auto now = rtsp_stream::launch_session_manager_t::clock_t::now();
  const crypto::aes_t key_a(16, 0x11);
  const crypto::aes_t key_b(16, 0x22);

  ASSERT_EQ(manager.register_session(make_session(30, "cert-a", "192.0.2.30", &key_a), 10s, now),
            rtsp_stream::launch_ticket_register_e::accepted);
  ASSERT_EQ(manager.register_session(make_session(31, "cert-b", "192.0.2.30", &key_b), 10s, now),
            rtsp_stream::launch_ticket_register_e::accepted);

  // Two plaintext clients behind the same visible address are intentionally
  // ambiguous. Encrypted RTSP can still distinguish them cryptographically.
  EXPECT_FALSE(manager.claim_plaintext("192.0.2.30", now));

  rtsp_stream::launch_session_manager_t encrypted_only_manager;
  ASSERT_EQ(encrypted_only_manager.register_session(make_session(32, "cert-c", "192.0.2.32", &key_a), 10s, now),
            rtsp_stream::launch_ticket_register_e::accepted);
  EXPECT_FALSE(encrypted_only_manager.claim_plaintext("192.0.2.32", now));

  constexpr std::string_view plaintext { "OPTIONS rtsp://host RTSP/1.0\r\nCSeq: 1\r\n\r\n" };
  crypto::aes_t iv(12, 0);
  iv[10] = 'C';
  iv[11] = 'R';
  crypto::cipher::gcm_t client_cipher { key_b, false };
  std::vector<std::uint8_t> tagged_cipher(
    crypto::cipher::round_to_pkcs7_padded(plaintext.size()) + crypto::cipher::tag_size);
  const auto encrypted_size = client_cipher.encrypt(
    plaintext, tagged_cipher.data(), &iv);
  ASSERT_GT(encrypted_size, 0);

  const std::array<char, 32> invalid_tagged_cipher {};
  EXPECT_FALSE(manager.claim_encrypted(
    "198.51.100.99",
    std::string_view { invalid_tagged_cipher.data(), invalid_tagged_cipher.size() },
    iv,
    now));

  auto claim = manager.claim_encrypted(
    "198.51.100.99",
    std::string_view { reinterpret_cast<const char *>(tagged_cipher.data()),
                       static_cast<std::size_t>(encrypted_size) + crypto::cipher::tag_size },
    iv,
    now);
  ASSERT_TRUE(claim);
  EXPECT_EQ(claim.session->id, 31U);
  EXPECT_EQ(std::string_view(reinterpret_cast<const char *>(claim.plaintext.data()), claim.plaintext.size()), plaintext);
}

namespace {
  using release_e = streaming::display_release_e;

  class DisplayHandshake: public testing::Test {
  protected:
    streaming::stream_lifecycle_t lifecycle;
    std::vector<std::pair<std::uint64_t, release_e>> releases;
    rtsp_stream::launch_session_manager_t tickets;
    static constexpr auto now = rtsp_stream::launch_session_manager_t::clock_t::time_point {};

    auto prepare() {
      return lifecycle.begin_display([this](auto generation, auto action) {
        releases.emplace_back(generation, action);
      });
    }
  };
}  // namespace

TEST_F(DisplayHandshake, FailedProbeBeforePublicationRollsBackOnce) {
  auto request = prepare();
  request.reset();
  ASSERT_EQ(releases.size(), 1u);
  EXPECT_EQ(releases.front().second, release_e::abandoned);
  EXPECT_TRUE(lifecycle.consume_release(releases.front().first));
  EXPECT_FALSE(lifecycle.consume_release(releases.front().first));
}

TEST_F(DisplayHandshake, MissingRtspRollsBackEvenWhenCountQueriesPruneBeforeTimer) {
  auto ticket = make_session(1, "first", "192.0.2.1");
  ticket->display_lease = prepare();
  ASSERT_EQ(tickets.register_session(std::move(ticket), 10s, now), rtsp_stream::launch_ticket_register_e::accepted);
  EXPECT_EQ(tickets.size(now + 9999ms), 1u);
  EXPECT_TRUE(releases.empty());
  EXPECT_EQ(tickets.size(now + 10s), 0u);
  EXPECT_EQ(tickets.prune(now + 11s), 0u);
  ASSERT_EQ(releases.size(), 1u);
  EXPECT_EQ(releases.front().second, release_e::abandoned);
}

TEST_F(DisplayHandshake, RetryAndPartialHandshakeShareDisplayUntilLastDeadline) {
  auto ticket = make_session(1, "first", "192.0.2.1");
  ticket->display_lease = prepare();
  tickets.register_session(std::move(ticket), 10s, now);
  auto retry = make_session(2, "first", "192.0.2.1");
  retry->display_lease = lifecycle.current();
  ASSERT_EQ(tickets.register_session(std::move(retry), 10s, now + 2s), rtsp_stream::launch_ticket_register_e::replaced);
  auto second = make_session(3, "second", "192.0.2.2");
  second->display_lease = lifecycle.current();
  tickets.register_session(std::move(second), 10s, now + 4s);
  EXPECT_EQ(tickets.next_expiration(), now + 12s);
  auto claim = tickets.claim_plaintext("192.0.2.1", now + 5s);
  ASSERT_TRUE(claim);
  EXPECT_TRUE(tickets.registered(*claim));
  EXPECT_EQ(tickets.next_expiration(), now + 14s);
  EXPECT_EQ(tickets.prune(now + 14s), 1u);
  EXPECT_TRUE(tickets.release(claim->id, 10s, now + 14s));
  claim.reset();
  EXPECT_TRUE(releases.empty());
  EXPECT_EQ(tickets.prune(now + 24s), 1u);
  ASSERT_EQ(releases.size(), 1u);
  EXPECT_EQ(releases.front().second, release_e::abandoned);
}

TEST_F(DisplayHandshake, LastDisconnectWaitsForAnotherHandshakeThatNeverFinishes) {
  auto video = prepare();
  video->video_ready.store(true);
  auto retry = make_session(2, "second", "192.0.2.2");
  retry->display_lease = lifecycle.current();
  tickets.register_session(std::move(retry), 10s, now);
  video->last_video_ended(true, true, true);
  video.reset();
  EXPECT_TRUE(releases.empty());
  EXPECT_EQ(tickets.prune(now + 10s), 1u);
  ASSERT_EQ(releases.size(), 1u);
  EXPECT_EQ(releases.front().second, release_e::terminate);
}

TEST_F(DisplayHandshake, SuccessfulHandoffUsesTheFinalVideoDecisionWithoutWaitingForPlayExpiry) {
  auto first = prepare();
  first->video_ready.store(true);
  auto ticket = make_session(2, "second", "192.0.2.2");
  ticket->display_lease = lifecycle.current();
  tickets.register_session(std::move(ticket), 10s, now);
  first->last_video_ended(true, true, true);
  first.reset();
  ASSERT_TRUE(releases.empty());

  auto announce = tickets.claim_plaintext("192.0.2.2", now + 1s);
  ASSERT_TRUE(announce);
  auto next = std::move(announce->display_lease);
  ASSERT_TRUE(next);
  EXPECT_TRUE(tickets.release(announce->id, 10s, now + 2s));
  next->video_ready.store(true);
  next->last_video_ended(true, false, false);
  next.reset();
  EXPECT_EQ(tickets.size(now + 3s), 1u);
  ASSERT_EQ(releases.size(), 1u);
  EXPECT_EQ(releases.front().second, release_e::pause);
  EXPECT_EQ(tickets.prune(now + 12s), 1u);
  EXPECT_EQ(releases.size(), 1u);
}

TEST_F(DisplayHandshake, LateReleaseAfterCancelCannotRollBackItsSuccessor) {
  auto old = prepare();
  old->video_ready.store(true);
  old->last_video_ended(true, true, true);
  lifecycle.invalidate();
  auto next = prepare();
  old.reset();
  ASSERT_EQ(releases.size(), 1u);
  EXPECT_FALSE(lifecycle.consume_release(releases.front().first));
  EXPECT_EQ(lifecycle.current(), next);
  next.reset();
  ASSERT_EQ(releases.size(), 2u);
  EXPECT_TRUE(lifecycle.consume_release(releases.back().first));
  EXPECT_EQ(releases.back().second, release_e::abandoned);
}

TEST_F(DisplayHandshake, RevocationRejectsLateAnnounceAndCannotUndoNewPreparation) {
  auto ticket = make_session(1, "first", "192.0.2.1");
  ticket->display_lease = prepare();
  tickets.register_session(std::move(ticket), 10s, now);
  auto socket = tickets.claim_plaintext("192.0.2.1", now);
  ASSERT_TRUE(socket);
  EXPECT_EQ(tickets.erase_client("first"), 1u);
  EXPECT_FALSE(tickets.registered(*socket));
  socket.reset();
  ASSERT_EQ(releases.size(), 1u);
  auto next = prepare();
  EXPECT_FALSE(lifecycle.consume_release(releases.front().first));
  lifecycle.invalidate();  // explicit cancel
  next.reset();
  EXPECT_FALSE(lifecycle.consume_release(releases.back().first));
}

TEST_F(DisplayHandshake, TicketExpiryDoesNotInterruptVideoOrTurnALostInitialPingIntoAppExit) {
  auto ticket = make_session(1, "first", "192.0.2.1");
  ticket->display_lease = prepare();
  auto video = ticket->display_lease;
  tickets.register_session(std::move(ticket), 10s, now);
  EXPECT_EQ(tickets.prune(now + 10s), 1u);
  EXPECT_TRUE(releases.empty());
  video->last_video_ended(true, true, true);
  video.reset();
  ASSERT_EQ(releases.size(), 1u);
  EXPECT_EQ(releases.front().second, release_e::abandoned);
}

TEST_F(DisplayHandshake, ConnectedClientHonoursPauseAndBothDisconnectOptions) {
  for (bool stop : { false, true }) {
    for (bool terminate : { false, true }) {
      auto video = prepare();
      video->video_ready.store(true);
      video->last_video_ended(true, stop, terminate);
      video.reset();
      ASSERT_FALSE(releases.empty());
      EXPECT_EQ(releases.back().second, !stop ? release_e::pause : terminate ? release_e::terminate : release_e::stop);
    }
  }
  auto desktop = prepare();
  desktop->video_ready.store(true);
  desktop->last_video_ended(false, false, false);
  desktop.reset();
  EXPECT_EQ(releases.back().second, release_e::restore);
}

TEST_F(DisplayHandshake, DeferredCleanupHasPriorityAndExcludesNewHttpUntilCompletion) {
  ASSERT_TRUE(lifecycle.begin_prepare());
  EXPECT_FALSE(lifecycle.reserve_cleanup());
  EXPECT_TRUE(lifecycle.end_prepare());
  EXPECT_FALSE(lifecycle.begin_prepare());
  ASSERT_TRUE(lifecycle.reserve_cleanup());
  EXPECT_FALSE(lifecycle.begin_prepare());
  lifecycle.end_cleanup();
  ASSERT_TRUE(lifecycle.begin_prepare());
  EXPECT_FALSE(lifecycle.end_prepare());
}

TEST(LaunchSessionManager, ExpiredTicketReleasesCompatibilityLease) {
  rtsp_stream::launch_session_manager_t manager;
  const auto now = rtsp_stream::launch_session_manager_t::clock_t::now();
  auto session = make_session(1001, "lease-cert", "192.0.2.1");
  bool released = false;
  session->nvidia_vsync_lease = std::shared_ptr<void>(new int {}, [&](void *value) {
    delete static_cast<int *>(value);
    released = true;
  });
  ASSERT_EQ(manager.register_session(session, 1s, now), rtsp_stream::launch_ticket_register_e::accepted);
  session.reset();
  EXPECT_FALSE(released);
  EXPECT_EQ(manager.prune(now + 2s), 1U);
  EXPECT_TRUE(released);
}

TEST(LaunchSessionManager, FinalClaimReleaseRenewsExpiryAndReleasesSessionResources) {
  rtsp_stream::launch_session_manager_t manager;
  const auto now = rtsp_stream::launch_session_manager_t::clock_t::now();
  auto session = make_session(1003, "renewed-lease", "192.0.2.3");
  std::weak_ptr<void> resource;
  session->nvidia_vsync_lease = std::make_shared<int>();
  resource = session->nvidia_vsync_lease;
  ASSERT_EQ(manager.register_session(session, 1s, now), rtsp_stream::launch_ticket_register_e::accepted);
  auto describe = manager.claim_plaintext("192.0.2.3", now);
  auto second = manager.claim_plaintext("192.0.2.3", now + 500ms);
  ASSERT_TRUE(describe);
  ASSERT_TRUE(second);
  session.reset();
  EXPECT_EQ(manager.prune(now + 2s), 0U);
  EXPECT_TRUE(manager.release(1003, 1s, now + 2s));
  describe.reset();
  EXPECT_EQ(manager.prune(now + 3s), 0U);
  EXPECT_TRUE(manager.release(1003, 1s, now + 3s));
  second.reset();
  EXPECT_EQ(manager.prune(now + 3999ms), 0U);
  EXPECT_FALSE(resource.expired());
  EXPECT_EQ(manager.prune(now + 4s), 1U);
  EXPECT_TRUE(resource.expired());
}

TEST(LaunchSessionManager, ActiveStreamRetainsCompatibilityLeaseAfterHandshakeClear) {
  rtsp_stream::launch_session_manager_t manager;
  auto session = make_session(1002, "lease-cert", "192.0.2.2");
  bool released = false;
  session->nvidia_vsync_lease = std::shared_ptr<void>(new int {}, [&](void *value) {
    delete static_cast<int *>(value);
    released = true;
  });
  ASSERT_EQ(manager.register_session(session, 1s), rtsp_stream::launch_ticket_register_e::accepted);
  auto active_stream_lease = session->nvidia_vsync_lease;
  session->nvidia_vsync_lease.reset();
  EXPECT_TRUE(manager.erase(session->id));
  session.reset();
  EXPECT_FALSE(released);
  active_stream_lease.reset();
  EXPECT_TRUE(released);
}

// --- the size of one message -------------------------------------------------------------------------------------------------------------------

namespace {
  constexpr std::size_t encrypted_header_size = 24;  // type and length (4), sequence number (4), GCM tag (16)
}

TEST(RtspMessageLimit, AnAnnounceOfSeveralKilobytesFits) {
  // an ANNOUNCE with automatic FEC and bitrate went past the old 2048-byte limit
  for (const std::size_t payload : { std::size_t { 1500 }, std::size_t { 2048 }, std::size_t { 2100 }, std::size_t { 4096 }, std::size_t { 8192 } }) {
    EXPECT_TRUE(rtsp_stream::rtsp_message_fits(rtsp_stream::RTSP_MAX_MESSAGE_SIZE, 0, encrypted_header_size, payload)) << payload;
  }
  EXPECT_GE(rtsp_stream::RTSP_MAX_MESSAGE_SIZE, std::size_t { 16 * 1024 });
}

TEST(RtspMessageLimit, TheLimitStaysSmall) {
  // a peer that is not known yet makes the host hold this much: it must not grow into a memory sink
  EXPECT_LE(rtsp_stream::RTSP_MAX_MESSAGE_SIZE, std::size_t { 64 * 1024 });
}

TEST(RtspMessageLimit, TheLastByteFitsAndOneMoreDoesNot) {
  constexpr auto capacity = rtsp_stream::RTSP_MAX_MESSAGE_SIZE;
  constexpr auto room = capacity - encrypted_header_size;
  EXPECT_TRUE(rtsp_stream::rtsp_message_fits(capacity, 0, encrypted_header_size, room));
  EXPECT_FALSE(rtsp_stream::rtsp_message_fits(capacity, 0, encrypted_header_size, room + 1));
}

TEST(RtspMessageLimit, ThePositionInTheBufferCounts) {
  constexpr auto capacity = rtsp_stream::RTSP_MAX_MESSAGE_SIZE;
  EXPECT_TRUE(rtsp_stream::rtsp_message_fits(capacity, 100, encrypted_header_size, capacity - 100 - encrypted_header_size));
  EXPECT_FALSE(rtsp_stream::rtsp_message_fits(capacity, 100, encrypted_header_size, capacity - 100 - encrypted_header_size + 1));
}

TEST(RtspMessageLimit, ALengthTheHeaderCannotEvenHoldIsRefusedWithoutWrapping) {
  constexpr auto capacity = rtsp_stream::RTSP_MAX_MESSAGE_SIZE;
  // the encrypted header declares up to 2^31 - 1 bytes; a sum with the buffer position must not wrap and let it through
  EXPECT_FALSE(rtsp_stream::rtsp_message_fits(capacity, 0, encrypted_header_size, 0x7fffffffu));
  EXPECT_FALSE(rtsp_stream::rtsp_message_fits(capacity, 0, encrypted_header_size, std::numeric_limits<std::uint64_t>::max()));
  EXPECT_FALSE(rtsp_stream::rtsp_message_fits(capacity, 0, encrypted_header_size, std::numeric_limits<std::uint64_t>::max() - encrypted_header_size + 1));
}

TEST(RtspMessageLimit, ABufferWithoutRoomForTheHeaderRefusesEverything) {
  EXPECT_FALSE(rtsp_stream::rtsp_message_fits(16, 0, encrypted_header_size, 0));
  EXPECT_FALSE(rtsp_stream::rtsp_message_fits(100, 90, encrypted_header_size, 0));
  EXPECT_FALSE(rtsp_stream::rtsp_message_fits(100, 101, 0, 0));  // used beyond the end
  EXPECT_TRUE(rtsp_stream::rtsp_message_fits(100, 76, encrypted_header_size, 0));
}

TEST(RtspMessageLimit, TheLogLineNamesThePeerTheLengthAndTheLimit) {
  const auto line = rtsp_stream::describe_oversized_rtsp_message("handle_read_encrypted_header()", "192.0.2.7", 20'000, rtsp_stream::RTSP_MAX_MESSAGE_SIZE);
  EXPECT_NE(line.find("handle_read_encrypted_header()"), std::string::npos) << line;
  EXPECT_NE(line.find("192.0.2.7"), std::string::npos) << line;
  EXPECT_NE(line.find("20000"), std::string::npos) << line;
  EXPECT_NE(line.find(std::to_string(rtsp_stream::RTSP_MAX_MESSAGE_SIZE)), std::string::npos) << line;
  EXPECT_EQ(line.find("at least"), std::string::npos) << line;
}

TEST(RtspMessageLimit, ALengthThatIsOnlyTheBytesReadSoFarSaysSo) {
  const auto line = rtsp_stream::describe_oversized_rtsp_message("read()", "198.51.100.4", 16'384, 16'384, false);
  EXPECT_NE(line.find("is at least 16384 bytes"), std::string::npos) << line;
}

TEST(RtspMessageLimit, AnUnknownPeerIsNamedAsSuch) {
  const auto line = rtsp_stream::describe_oversized_rtsp_message("read()", "", 1, 2);
  EXPECT_NE(line.find("(unknown)"), std::string::npos) << line;
}
