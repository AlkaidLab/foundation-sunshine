/**
 * @file tests/unit/test_rtsp.cpp
 * @brief Tests for launch-ticket lifecycle and RTSP claim routing.
 */

#include <array>
#include <future>
#include <thread>
#include <limits>
#include <string>

#include "src/launch_session_manager.h"
#include "src/rtsp.h"
#include "src/streaming/last_video_session.h"
#include "src/streaming/stream_cleanup.h"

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
  EXPECT_TRUE(manager.erase(11));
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
  using stream::session::last_video_session_t;
  using stream::session::stop_reason_e;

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

TEST(StreamCleanup, PreparationAndWorkerSerializeTasksWithoutBlockingRtspEvenOnFailure) {
  using work_t = streaming::stream_cleanup_t::work_t;
  boost::asio::io_context io;
  streaming::stream_lifecycle_t lifecycle;
  std::atomic_int errors {};
  std::promise<void> resume;
  auto gate = resume.get_future();
  streaming::stream_cleanup_t cleanup { io, lifecycle, [&](const char *) { ++errors; } };
  std::vector<int> order;
  ASSERT_TRUE(lifecycle.begin_prepare());
  cleanup.post([&]() -> work_t {
    order.push_back(1);
    return [&] {
      gate.wait();
      throw std::runtime_error("worker failure");
    };
  });
  cleanup.post([&]() -> work_t {
    order.push_back(2);
    throw std::runtime_error("executor failure");
  });
  cleanup.post([&]() -> work_t {
    order.push_back(3);
    return {};
  });
  auto guard = boost::asio::make_work_guard(io);
  io.poll();
  EXPECT_TRUE(order.empty());
  cleanup.end_prepare();
  boost::asio::post(io, [&] {
    EXPECT_EQ(order, (std::vector<int> { 1 }));
    EXPECT_FALSE(lifecycle.begin_prepare());
    resume.set_value();
  });
  io.poll();
  cleanup.join();
  guard.reset();
  io.run();
  EXPECT_EQ(order, (std::vector<int> { 1, 2, 3 }));
  EXPECT_EQ(errors, 2);
  EXPECT_FALSE(lifecycle.display_busy());
  EXPECT_TRUE(lifecycle.begin_prepare());
  cleanup.end_prepare();
}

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

TEST_F(DisplayHandshake, ReconnectTimeoutReleasesDisplayAndHonoursEarlierVideoDisconnectOnce) {
  last_video_session_t policy;
  auto video = prepare();
  video->video_connected();
  auto retry = make_session(2, "second", "192.0.2.2");
  retry->display_lease = lifecycle.current();
  tickets.register_session(std::move(retry), 10s, now);
  video->video_ended(1, release_e::restore);
  policy.video_ended(1, true, true, 42);
  video.reset();
  EXPECT_TRUE(releases.empty());
  EXPECT_FALSE(policy.take_if_idle(false, tickets.has_unstarted_session()));
  EXPECT_EQ(tickets.prune(now + 10s), 1u);
  ASSERT_EQ(releases.size(), 1u);
  EXPECT_EQ(releases.front().second, release_e::restore);
  auto stop = policy.take_if_idle(false, tickets.has_unstarted_session());
  ASSERT_TRUE(stop);
  EXPECT_EQ(stop->terminate_run, 42u);
  EXPECT_FALSE(policy.take_if_idle(false, false));
}

TEST_F(DisplayHandshake, SuccessfulHandoffUsesTheFinalVideoDecisionWithoutWaitingForPlayExpiry) {
  auto first = prepare();
  first->video_connected();
  auto ticket = make_session(2, "second", "192.0.2.2");
  ticket->display_lease = lifecycle.current();
  tickets.register_session(std::move(ticket), 10s, now);
  last_video_session_t policy;
  first->video_ended(1, release_e::restore);
  policy.video_ended(1, true, true, 42);
  first.reset();
  ASSERT_TRUE(releases.empty());

  auto announce = tickets.claim_plaintext("192.0.2.2", now + 1s);
  ASSERT_TRUE(announce);
  auto next = std::move(announce->display_lease);
  ASSERT_TRUE(next);
  tickets.mark_started(*announce);
  EXPECT_FALSE(tickets.has_unstarted_session());
  EXPECT_FALSE(policy.take_if_idle(true, tickets.has_unstarted_session()));
  EXPECT_TRUE(tickets.release(announce->id, 10s, now + 2s));
  next->video_connected();
  next->video_ended(2, release_e::pause);
  policy.video_ended(2, false, true, 43);  // Host stopped the successful successor.
  EXPECT_FALSE(policy.take_if_idle(false, tickets.has_unstarted_session()));
  next.reset();
  EXPECT_EQ(tickets.size(now + 3s), 1u);
  ASSERT_EQ(releases.size(), 1u);
  EXPECT_EQ(releases.front().second, release_e::pause);
  EXPECT_EQ(tickets.prune(now + 12s), 1u);
  EXPECT_EQ(releases.size(), 1u);
}

TEST_F(DisplayHandshake, LateReleaseAfterCancelCannotRollBackItsSuccessor) {
  auto old = prepare();
  old->video_connected();
  old->video_ended(1, release_e::restore);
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

TEST_F(DisplayHandshake, LostInitialPingRestoresDisplayWithoutStoppingApplication) {
  for (bool control_connected : { false, true }) {
    last_video_session_t policy;
    auto ticket = make_session(1, "first", "192.0.2.1");
    ticket->display_lease = prepare();
    auto video = ticket->display_lease;
    tickets.register_session(ticket, 10s, now);
    tickets.mark_started(*ticket);
    ticket->display_lease.reset();
    ticket.reset();
    if (control_connected) {
      ASSERT_TRUE(tickets.erase(1));
    }
    EXPECT_FALSE(tickets.has_unstarted_session());
    EXPECT_TRUE(releases.empty());
    video->video_ended(0, release_e::restore);
    policy.video_ended(0, true, true, 42);
    EXPECT_FALSE(policy.take_if_idle(false, false));
    video.reset();
    ASSERT_EQ(releases.size(), 1u);
    EXPECT_EQ(releases.front().second, release_e::abandoned);
    ASSERT_TRUE(lifecycle.consume_release(releases.front().first));
    tickets.prune(now + 10s);
    EXPECT_FALSE(policy.pending());
    releases.clear();
  }
}

TEST(LastVideoSession, ActualDisconnectHonoursBothSettingsAndExplicitStopsWithoutADisplay) {
  for (const auto reason : { stop_reason_e::control_disconnect, stop_reason_e::video_ended,
                             stop_reason_e::audio_ended, stop_reason_e::control_timeout,
                             stop_reason_e::protocol_error, stop_reason_e::client_cancel, stop_reason_e::host_terminate }) {
    for (bool stop : { false, true }) {
      for (bool terminate : { false, true }) {
        last_video_session_t policy;
        policy.video_ended(1, policy.automatic(reason, stop), terminate, 42);
        const auto result = policy.take_if_idle(false, false);
        const bool automatic = stop && reason != stop_reason_e::client_cancel && reason != stop_reason_e::host_terminate;
        ASSERT_EQ(result.has_value(), automatic);
        if (result) {
          EXPECT_EQ(result->terminate_run, terminate ? 42u : 0u);
        }
        EXPECT_FALSE(policy.take_if_idle(false, false));
      }
    }
  }
}

TEST(LastVideoSession, ActiveVideoAndLateHandshakeBothDeferTheDecision) {
  last_video_session_t policy;
  policy.video_ended(1, true, true, 42);
  EXPECT_FALSE(policy.take_if_idle(true, false));
  EXPECT_FALSE(policy.take_if_idle(false, true));  // Published after the initial idle check.
  EXPECT_FALSE(policy.take_if_idle(true, true));
  policy.video_ended(0, true, true, 43);  // A failed successor cannot target a new run.
  const auto stop = policy.take_if_idle(false, false);
  ASSERT_TRUE(stop);
  EXPECT_EQ(stop->terminate_run, 42u);
}

TEST(LastVideoSession, ReconnectFailureNeverEscalatesAStreamOnlyStopToAppExit) {
  last_video_session_t policy;
  policy.video_ended(1, true, false, 42);
  EXPECT_FALSE(policy.take_if_idle(false, true));
  policy.video_ended(0, true, true, 43);
  const auto stop = policy.take_if_idle(false, false);
  ASSERT_TRUE(stop);
  EXPECT_EQ(stop->terminate_run, 0u);
}

TEST(LastVideoSession, SuccessfulSuccessorReplacesTheRunAndForcedStopCancelsTheDecision) {
  last_video_session_t policy;
  policy.video_ended(1, true, true, 42);
  EXPECT_FALSE(policy.take_if_idle(true, false));
  policy.video_ended(2, true, true, 43);
  auto stop = policy.take_if_idle(false, false);
  ASSERT_TRUE(stop);
  EXPECT_EQ(stop->terminate_run, 43u);

  policy.video_ended(3, true, true, 44);
  EXPECT_FALSE(policy.take_if_idle(false, true));
  policy.cancel();
  EXPECT_FALSE(policy.take_if_idle(false, false));
}

TEST(LastVideoSession, NoAppAtLaunchCannotTargetALaterRun) {
  last_video_session_t policy;
  policy.video_ended(1, true, true, 0);
  const auto stop = policy.take_if_idle(false, false);
  ASSERT_TRUE(stop);
  EXPECT_EQ(stop->terminate_run, 0u);
}

TEST_F(DisplayHandshake, DisplayReleaseAndAppTerminationHaveIndependentLifetimes) {
  last_video_session_t policy;
  auto display = prepare();
  display->video_connected();
  display->video_ended(1, release_e::restore);
  policy.video_ended(1, true, true, 42);
  const auto stop = policy.take_if_idle(false, false);
  ASSERT_TRUE(stop);
  EXPECT_EQ(stop->terminate_run, 42u);
  EXPECT_TRUE(releases.empty());  // Display still held.
  display.reset();
  ASSERT_EQ(releases.size(), 1u);
  EXPECT_TRUE(lifecycle.consume_release(releases.front().first));
  EXPECT_FALSE(policy.take_if_idle(false, false));  // No second application action.
}

TEST_F(DisplayHandshake, DeferredCleanupHasPriorityAndExcludesNewHttpUntilCompletion) {
  ASSERT_TRUE(lifecycle.begin_prepare());
  lifecycle.queue_cleanup();
  EXPECT_FALSE(lifecycle.can_clean());
  EXPECT_TRUE(lifecycle.end_prepare());
  EXPECT_FALSE(lifecycle.begin_prepare());
  ASSERT_TRUE(lifecycle.can_clean());
  EXPECT_FALSE(lifecycle.begin_prepare());
  lifecycle.end_cleanup();
  ASSERT_TRUE(lifecycle.begin_prepare());
  EXPECT_FALSE(lifecycle.end_prepare());
}

TEST_F(DisplayHandshake, AFailedSecondVideoNeverOverwritesThePreviousDisplayDecision) {
  for (const auto action : { release_e::pause, release_e::restore }) {
    auto first = prepare();
    auto pending = lifecycle.current();
    first->video_connected();
    first->video_ended(1, action);
    first.reset();
    pending->video_ended(0, action == release_e::pause ? release_e::restore : release_e::pause);
    pending.reset();
    ASSERT_FALSE(releases.empty());
    EXPECT_EQ(releases.back().second, action);
    EXPECT_TRUE(lifecycle.consume_release(releases.back().first));
  }
}

TEST_F(DisplayHandshake, LastReadyVideoWinsEvenWithOverlappingUnreadyThreads) {
  auto video = prepare();
  video->video_connected();
  video->video_connected();
  video->video_ended(1, release_e::pause);
  EXPECT_TRUE(releases.empty());
  video->video_ended(2, release_e::restore);
  video->video_ended(0, release_e::pause);
  video.reset();
  ASSERT_EQ(releases.size(), 1u);
  EXPECT_EQ(releases.front().second, release_e::restore);
}

TEST_F(DisplayHandshake, FailedResumeAtEitherSideOfExpiryCannotEraseDisplayRestoration) {
  for (const auto offset : { 9999ms, 10000ms }) {
    releases.clear();
    auto a = prepare();
    a->video_connected();
    auto b = make_session(2, "b", "192.0.2.12");
    b->display_lease = lifecycle.current();
    tickets.register_session(std::move(b), 10s, now);
    last_video_session_t policy;
    policy.video_ended(1, true, true, 42);
    a->video_ended(1, release_e::restore);
    a.reset();
    ASSERT_TRUE(lifecycle.begin_prepare());
    tickets.prune(now + offset);
    auto existing = lifecycle.current();
    // At the boundary HTTP must return busy even before Asio runs the deleter.
    EXPECT_EQ(lifecycle.awaiting_release(), offset == 10000ms);
    EXPECT_EQ(bool(existing), offset == 9999ms);
    existing.reset();  // Resume failed before publishing a ticket.
    lifecycle.end_prepare();
    tickets.prune(now + 11s);
    ASSERT_EQ(releases.size(), 1u);
    EXPECT_EQ(releases.front().second, release_e::restore);
    EXPECT_TRUE(lifecycle.consume_release(releases.front().first));
    EXPECT_FALSE(lifecycle.awaiting_release());
    const auto stop = policy.take_if_idle(false, tickets.has_unstarted_session());
    ASSERT_TRUE(stop);
    EXPECT_EQ(stop->terminate_run, 42u);
  }
}

TEST(LastVideoSession, StopBeforeFirstPingCannotAcquireAStopOrder) {
  using namespace stream::session;
  lifecycle_t video { state_e::RUNNING };
  ASSERT_TRUE(video.request_stop(stop_reason_e::control_timeout));
  EXPECT_FALSE(video.mark_video_ready());
  EXPECT_FALSE(video.snapshot().video_ready);
  EXPECT_EQ(video.snapshot().video_stop_order, 0u);
}

TEST(LastVideoSession, ConcurrentPingAndStopCommitOneConsistentOutcome) {
  using namespace stream::session;
  lifecycle_t video { state_e::RUNNING };
  std::thread stop([&] { EXPECT_TRUE(video.request_stop(stop_reason_e::host_terminate)); });
  const bool ready = video.mark_video_ready();
  stop.join();
  const auto ended = video.snapshot();
  EXPECT_EQ(ended.video_ready, ready);
  EXPECT_EQ(ended.video_stop_order != 0, ready);
  EXPECT_FALSE(video.mark_video_ready());
}

TEST_F(DisplayHandshake, MixedStopsUseAcceptedStopOrderRegardlessOfJoinOrder) {
  using namespace stream::session;
  for (bool host_last : { false, true }) {
    for (bool reverse_join : { false, true }) {
      lifecycle_t earlier { state_e::RUNNING }, later { state_e::RUNNING };
      ASSERT_TRUE(earlier.mark_video_ready());
      ASSERT_TRUE(later.mark_video_ready());
      const auto host = stop_reason_e::host_terminate;
      const auto natural = stop_reason_e::control_disconnect;
      ASSERT_TRUE(earlier.request_stop(host_last ? natural : host));
      ASSERT_TRUE(later.request_stop(host_last ? host : natural));
      ASSERT_FALSE(earlier.request_stop(host_last ? host : natural));
      ASSERT_LT(earlier.snapshot().video_stop_order, later.snapshot().video_stop_order);

      last_video_session_t policy;
      auto display = prepare();
      display->video_connected();
      display->video_connected();
      auto join = [&](const lifecycle_t &video) {
        const auto stopped = video.snapshot();
        const bool automatic = policy.automatic(stopped.stop_reason, true);
        policy.video_ended(stopped.video_stop_order, automatic, true, 42);
        display->video_ended(stopped.video_stop_order, automatic ? release_e::restore : release_e::pause);
      };
      join(reverse_join ? later : earlier);
      EXPECT_FALSE(policy.take_if_idle(true, false));
      join(reverse_join ? earlier : later);
      display.reset();
      const auto decision = policy.take_if_idle(false, false);
      ASSERT_EQ(decision.has_value(), !host_last);
      if (decision) EXPECT_EQ(decision->terminate_run, 42u);
      ASSERT_FALSE(releases.empty());
      EXPECT_EQ(releases.back().second, host_last ? release_e::pause : release_e::restore);
      EXPECT_TRUE(lifecycle.consume_release(releases.back().first));
    }
  }
}

TEST_F(DisplayHandshake, PlayOnlyTicketDoesNotShortenAHealthyClientsReconnect) {
  auto ticket = make_session(1, "cert", "192.0.2.1");
  ticket->display_lease = prepare();
  auto video = ticket->display_lease;
  ASSERT_EQ(tickets.register_session(ticket, 10s, now), rtsp_stream::launch_ticket_register_e::accepted);
  for (int i = 1; i <= 5; ++i) {
    ASSERT_TRUE(tickets.claim_plaintext("192.0.2.1", now + i * 9s));
    ASSERT_TRUE(tickets.release(1, 10s, now + i * 9s));
  }
  ASSERT_TRUE(tickets.claim_plaintext("192.0.2.1", now + 54s));
  tickets.mark_started(*ticket);
  ticket->display_lease.reset();
  video->video_connected();
  ASSERT_TRUE(tickets.release(1, 10s, now + 54s));
  auto retry = make_session(2, "cert", "192.0.2.1");
  retry->display_lease = lifecycle.current();
  ASSERT_EQ(tickets.register_session(retry, 10s, now + 59s), rtsp_stream::launch_ticket_register_e::replaced);
  EXPECT_EQ(retry->handshake_deadline, now + 119s);
  EXPECT_EQ(tickets.prune(now + 60s), 0u);
  EXPECT_TRUE(tickets.has_unstarted_session());
}

TEST_F(DisplayHandshake, AnnounceWithoutVideoCannotRefreshTheSameClientsDeadline) {
  auto first = make_session(1, "cert", "192.0.2.1");
  first->display_lease = prepare();
  auto video = first->display_lease;
  ASSERT_EQ(tickets.register_session(first, 10s, now), rtsp_stream::launch_ticket_register_e::accepted);
  ASSERT_TRUE(tickets.claim_plaintext("192.0.2.1", now));
  tickets.mark_started(*first);
  first->display_lease.reset();
  ASSERT_TRUE(tickets.release(1, 10s, now + 1s));
  auto retry = make_session(2, "cert", "192.0.2.1");
  retry->display_lease = lifecycle.current();
  ASSERT_EQ(tickets.register_session(retry, 10s, now + 9s), rtsp_stream::launch_ticket_register_e::replaced);
  EXPECT_EQ(retry->handshake_deadline, now + 60s);
}

TEST_F(DisplayHandshake, PartialRequestsAndHttpReplacementCannotRenewTheAbsoluteDeadline) {
  auto ticket = make_session(1, "cert", "192.0.2.1");
  ticket->display_lease = prepare();
  tickets.register_session(std::move(ticket), 10s, now);
  for (int i = 1; i <= 6; ++i) {
    auto claim = tickets.claim_plaintext("192.0.2.1", now + i * 9s);
    ASSERT_TRUE(claim);
    ASSERT_TRUE(tickets.release(claim->id, 10s, now + i * 9s));
  }
  auto retry = make_session(2, "cert", "192.0.2.1");
  retry->display_lease = lifecycle.current();
  EXPECT_EQ(tickets.register_session(std::move(retry), 10s, now + 55s), rtsp_stream::launch_ticket_register_e::replaced);
  auto second = make_session(3, "other", "192.0.2.2");
  second->display_lease = lifecycle.current();
  tickets.register_session(std::move(second), 10s, now + 58s);
  auto claimed = tickets.claim_plaintext("192.0.2.1", now + 59s);
  ASSERT_TRUE(claimed);
  EXPECT_EQ(claimed->handshake_deadline, now + 60s);
  EXPECT_EQ(tickets.next_expiration(), now + 60s);
  EXPECT_EQ(tickets.prune(now + 60s), 2u);
  EXPECT_FALSE(tickets.registered(*claimed));
  EXPECT_FALSE(tickets.release(claimed->id, 10s, now + 60s));
  claimed.reset();
  ASSERT_EQ(releases.size(), 1u);
  EXPECT_EQ(releases.front().second, release_e::abandoned);
}

TEST_F(DisplayHandshake, LateAnnounceOnlyGetsTheRemainingTimeForItsFirstVideoPing) {
  const auto deadline = now + 60s;
  EXPECT_EQ(streaming::remaining_handshake_time(deadline, 10s, now), 10s);
  EXPECT_EQ(streaming::remaining_handshake_time(deadline, 10s, now + 59700ms), 300ms);
  EXPECT_EQ(streaming::remaining_handshake_time(deadline, 10s, now + 60s), 0ms);
  EXPECT_EQ(streaming::remaining_handshake_time(deadline, 10s, now + 61s), 0ms);
}

TEST_F(DisplayHandshake, ExplicitLongTimeoutAndNewHealthySessionsKeepTheirOwnBudget) {
  auto owner = prepare();
  auto first = make_session(1, "first", "192.0.2.1");
  first->display_lease = owner;
  tickets.register_session(std::move(first), 90s, now);
  EXPECT_EQ(tickets.next_expiration(), now + 90s);
  owner->video_connected();
  tickets.clear();
  auto joined = make_session(2, "second", "192.0.2.2");
  joined->display_lease = owner;
  EXPECT_EQ(tickets.register_session(joined, 10s, now + 300s), rtsp_stream::launch_ticket_register_e::accepted);
  EXPECT_EQ(joined->handshake_deadline, now + 360s);
  owner->video_ended(1, release_e::pause);
}

TEST_F(DisplayHandshake, PendingHandoffCannotRestartTheBudgetAfterTheLastDisconnect) {
  using clock = streaming::display_lease_t::clock;
  auto video = prepare();
  video->video_connected();
  auto pending = lifecycle.current();
  const auto before = clock::now();
  EXPECT_EQ(pending->handshake_deadline(before, 60s), before + 60s);
  video->video_ended(1, release_e::restore);
  const auto after = clock::now();
  video.reset();
  // A third client arrives near the end of the pending client's budget.
  auto third = make_session(3, "third", "192.0.2.3");
  third->display_lease = lifecycle.current();
  ASSERT_EQ(tickets.register_session(third, 10s, after + 55s), rtsp_stream::launch_ticket_register_e::accepted);
  EXPECT_GE(third->handshake_deadline, before + 60s);
  EXPECT_LE(third->handshake_deadline, after + 60s);
  third.reset();
  pending.reset();
  EXPECT_EQ(tickets.prune(after + 60s), 1u);
  ASSERT_EQ(releases.size(), 1u);
  EXPECT_EQ(releases.front().second, release_e::restore);
}

TEST_F(DisplayHandshake, TrayRemainsExcludedDuringJoinAndUntilCleanupWorkerReturns) {
  EXPECT_FALSE(lifecycle.display_busy());
  ASSERT_TRUE(lifecycle.begin_prepare());
  EXPECT_TRUE(lifecycle.display_busy());
  auto video = prepare();
  EXPECT_FALSE(lifecycle.display_stable());
  lifecycle.end_prepare();
  EXPECT_TRUE(lifecycle.display_stable());
  EXPECT_TRUE(lifecycle.display_busy());  // No longer in the slot table, join has not finished.
  video.reset();
  EXPECT_FALSE(lifecycle.display_stable());
  EXPECT_TRUE(lifecycle.display_busy());  // Last owner gone, cleanup not yet posted.
  lifecycle.queue_cleanup();
  ASSERT_TRUE(lifecycle.consume_release(releases.back().first));
  EXPECT_TRUE(lifecycle.display_busy());  // Restore is still running.
  lifecycle.end_cleanup();
  EXPECT_FALSE(lifecycle.display_busy());
  lifecycle.shutdown();
  EXPECT_TRUE(lifecycle.display_busy());
}

TEST_F(DisplayHandshake, QueuedCancelAndWorkerCompletionExcludeLaunchUntilLastCleanup) {
  lifecycle.queue_cleanup();  // Cancel accepted but Asio has not yet run.
  EXPECT_FALSE(lifecycle.begin_prepare());
  lifecycle.queue_cleanup();
  EXPECT_TRUE(lifecycle.can_clean());
  lifecycle.end_cleanup();   // Slow display worker returned.
  EXPECT_FALSE(lifecycle.begin_prepare());
  lifecycle.shutdown();
  lifecycle.end_cleanup();
  EXPECT_TRUE(lifecycle.stopping());
  EXPECT_FALSE(lifecycle.begin_prepare());
}

TEST_F(DisplayHandshake, ConcurrentPrepareExitAndCleanupReservationCannotLoseWakeup) {
  for (int i = 0; i < 100; ++i) {
    ASSERT_TRUE(lifecycle.begin_prepare());
    std::promise<void> start;
    auto signal = start.get_future();
    bool may_run = false;
    std::thread rtsp([&] {
      signal.wait();
      lifecycle.queue_cleanup();
      may_run = lifecycle.can_clean();
    });
    start.set_value();
    const auto wake = lifecycle.end_prepare();
    rtsp.join();
    EXPECT_TRUE(may_run || wake);
    EXPECT_FALSE(lifecycle.begin_prepare());
    lifecycle.end_cleanup();
  }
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
