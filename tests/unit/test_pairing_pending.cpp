/**
 * @file tests/unit/test_pairing_pending.cpp
 * @brief Pending-PIN lifecycle, long-poll and boundary tests.
 */
#include "test_temp_paths.h"
#include "src/http/client.h"
#include "src/http/server.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <gtest/gtest.h>
#include <memory>
#include <nlohmann/json.hpp>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <vector>


#include <boost/asio.hpp>
#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/xml_parser.hpp>

#include "src/config.h"
#include "src/confighttp/pairing.h"
#include "src/confighttp/local_auth_token.h"
#include "src/crypto.h"
#include "src/globals.h"
#include "src/tray/tray_state.h"
#include "src/nvhttp.h"
#include "src/nvhttp/pairing.h"
#include "src/nvhttp/pairing_pending.h"
#include "src/remote_connect/service.h"
#include "src/utility.h"

namespace {
  using namespace std::chrono_literals;
  namespace fs = std::filesystem;
  namespace pt = boost::property_tree;

  struct PairRequest {
    std::jthread thread;
    std::future<std::shared_ptr<web::ClientResponse>> response;
  };

  class PairingPending: public testing::Test {
  protected:
    fs::path directory;
    std::unique_ptr<confighttp::https_server_t> api_server;
    std::unique_ptr<web::Server<web::HTTP>> pair_server;
    std::thread api_listener;
    std::thread pair_listener;
    unsigned short api_port = 0;
    unsigned short pair_port = 0;
    std::string previous_username;
    std::string previous_password;
    std::string previous_salt;
    bool previous_pin_stdin = false;
    std::vector<std::unique_ptr<PairRequest>> pair_requests;

    template <class Server>
    unsigned short
    start_server(Server &server, std::thread &listener) {
      server.config.address = "127.0.0.1";
      server.config.port = 0;
      server.config.thread_pool_size = 4;
      auto ready = std::make_shared<std::promise<unsigned short>>();
      auto signaled = std::make_shared<std::atomic_bool>(false);
      auto port = ready->get_future();
      listener = std::thread([&server, ready, signaled] {
        try {
          server.start([ready, signaled](unsigned short bound_port) {
            signaled->store(true);
            ready->set_value(bound_port);
          });
        }
        catch (...) {
          if (!signaled->exchange(true)) {
            ready->set_exception(std::current_exception());
          }
        }
      });
      if (port.wait_for(10s) != std::future_status::ready) {
        throw std::runtime_error("test listener did not start");
      }
      return port.get();
    }

    void
    SetUp() override {
      previous_username = config::sunshine.username;
      previous_password = config::sunshine.password;
      previous_salt = config::sunshine.salt;
      previous_pin_stdin = config::sunshine.flags[config::flag::PIN_STDIN];
      config::sunshine.username = "pairing-pending-test";
      config::sunshine.salt = "pairing-pending-test-salt";
      config::sunshine.password = util::hex(crypto::hash("pairing-test-password" + config::sunshine.salt)).to_string();
      config::sunshine.flags[config::flag::PIN_STDIN] = false;
      nvhttp::clear_preset_pin();
      nvhttp::reset_pairing_sessions_for_test();
      nvhttp::set_pending_pair_timeout_for_test(5s);

      directory = test_support::unique_temp_path("sunshine-pairing-pending");
      fs::create_directories(directory);
      const auto credentials = crypto::gen_creds("localhost", 2048);
      std::ofstream(directory / "cert.pem") << credentials.x509;
      std::ofstream(directory / "key.pem") << credentials.pkey;

      api_server = std::make_unique<confighttp::https_server_t>(
        (directory / "cert.pem").string(), (directory / "key.pem").string());
      confighttp::pairing::register_routes(*api_server);
      api_port = start_server(*api_server, api_listener);

      pair_server = std::make_unique<web::Server<web::HTTP>>();
      pair_server->resource["^/pair$"]["GET"] = nvhttp::pairing::pair_http;
      pair_port = start_server(*pair_server, pair_listener);
    }

    void
    TearDown() override {
      for (const auto &request : nvhttp::get_pending_pair_requests().requests) {
        nvhttp::reject_pending_pair_request(request.id);
      }
      pair_requests.clear();

      if (pair_server) {
        pair_server->stop();
      }
      if (api_server) {
        api_server->stop();
      }
      if (pair_listener.joinable()) {
        pair_listener.join();
      }
      if (api_listener.joinable()) {
        api_listener.join();
      }
      pair_server.reset();
      api_server.reset();

      nvhttp::reset_pairing_sessions_for_test();
      config::sunshine.flags[config::flag::PIN_STDIN] = previous_pin_stdin;
      config::sunshine.username = previous_username;
      config::sunshine.password = previous_password;
      config::sunshine.salt = previous_salt;
      test_support::remove_tree_quiet(directory);
    }

    std::unique_ptr<web::Client<web::HTTPS>>
    api(int timeout_seconds = 5) {
      auto client = std::make_unique<web::Client<web::HTTPS>>(
        "127.0.0.1:" + std::to_string(api_port), false);
      client->config.timeout = timeout_seconds;
      client->config.timeout_connect = 5;
      return client;
    }

    static web::CaseInsensitiveMultimap
    credentials() {
      return { { "Authorization", "Basic cGFpcmluZy1wZW5kaW5nLXRlc3Q6cGFpcmluZy10ZXN0LXBhc3N3b3Jk" } };
    }

    PairRequest &
    startPair(const std::string &uniqueid, const std::string &name, const std::string &name_argument = "clientname") {
      auto client = std::make_unique<web::Client<web::HTTP>>(
        "127.0.0.1:" + std::to_string(pair_port), false);
      client->config.timeout = 10;

      auto promise = std::make_shared<std::promise<std::shared_ptr<web::ClientResponse>>>();
      auto future = promise->get_future();
      auto holder = std::make_unique<PairRequest>();
      holder->response = std::move(future);
      holder->thread = std::jthread(
        [client = std::move(client), promise, uniqueid, name, name_argument]() mutable {
          try {
            const auto target = "/pair?uniqueid=" + web::Percent::encode(uniqueid) +
                                "&clientcert=3000" +
                                "&salt=00112233445566778899aabbccddeeff" +
                                "&phrase=getservercert&" + name_argument + "=" + web::Percent::encode(name);
            promise->set_value(client->request("GET", target));
          }
          catch (...) {
            promise->set_exception(std::current_exception());
          }
        });
      pair_requests.push_back(std::move(holder));
      return *pair_requests.back();
    }

    void
    startSocketPair(boost::asio::ip::tcp::socket &socket, const std::string &following = {},
                    const std::string &uid = "retry", const std::string &cert = "3000") {
      socket.connect({ boost::asio::ip::address_v4::loopback(), pair_port });
      const std::string query = "GET /pair?uniqueid=" + uid + "&clientcert=" + cert + "&salt=00112233445566778899aabbccddeeff"
                                "&phrase=getservercert&clientname=Phone HTTP/1.1\r\nHost: localhost\r\n\r\n";
      boost::asio::write(socket, boost::asio::buffer(query + following));
    }

    void
    expectPinXml(boost::asio::ip::tcp::socket &socket, const std::string &id) {
      ASSERT_TRUE(nvhttp::pin_for_pending_request(id, "1234", "Phone"));
      std::string data;
      boost::system::error_code ec;
      boost::asio::read(socket, boost::asio::dynamic_buffer(data), ec);
      EXPECT_EQ(ec, boost::asio::error::eof);
      EXPECT_NE(data.find("status_code=\"200\""), std::string::npos);
      EXPECT_EQ(data.find("HTTP/1.", 1), std::string::npos);
    }

    bool
    waitForReadEnd(const std::string &id) {
      const auto deadline = std::chrono::steady_clock::now() + 2s;
      while (std::chrono::steady_clock::now() < deadline) {
        if (nvhttp::pairing_pending::read_ended_for_test(id)) return true;
        std::this_thread::sleep_for(10ms);
      }
      return false;
    }

    bool
    waitForPendingCount(std::size_t expected, std::chrono::milliseconds timeout = 5s) {
      const auto deadline = std::chrono::steady_clock::now() + timeout;
      while (std::chrono::steady_clock::now() < deadline) {
        if (nvhttp::get_pending_pair_requests().requests.size() == expected) {
          return true;
        }
        std::this_thread::sleep_for(10ms);
      }
      return nvhttp::get_pending_pair_requests().requests.size() == expected;
    }

    std::pair<std::string, nlohmann::json>
    getPending(const std::string &query = "", int timeout_seconds = 5) {
      auto client = api(timeout_seconds);
      const auto response = client->request("GET", "/api/pairing/pending" + query, "", credentials());
      if (response->status_code != "200 OK") {
        return { response->status_code, nlohmann::json::object() };
      }
      return { response->status_code, nlohmann::json::parse(response->content.string()) };
    }

    std::shared_ptr<web::ClientResponse>
    deletePending(const std::string &id) {
      auto client = api();
      return client->request("DELETE", "/api/pairing/pending/" + id, "", credentials());
    }

    void
    expectPairStatus(PairRequest &pair, int expected_status) {
      ASSERT_EQ(pair.response.wait_for(5s), std::future_status::ready);
      const auto response = pair.response.get();
      ASSERT_TRUE(response);
      pt::ptree tree;
      std::istringstream stream(response->content.string());
      ASSERT_NO_THROW(pt::read_xml(stream, tree));
      EXPECT_EQ(tree.get<int>("root.<xmlattr>.status_code"), expected_status);
    }
  };
}  // namespace

#ifdef PAIRING_PENDING_TEST_STUBS
namespace test_support {
  extern std::string active_pairing_invite;
}

TEST_F(PairingPending, CombinedConsentRequiresBothTheSelectedRequestAndItsInvitation) {
  namespace pending = nvhttp::pairing_pending;
  const std::string id(64, 'a');
  std::lock_guard lock { remote_connect::paired_enrollment_mutex() };
  test_support::active_pairing_invite = id;
  auto reset = util::fail_guard([] { test_support::active_pairing_invite.clear(); });
  web::detail::ResponseChannel channel;
  channel.begin_stream = [](bool) {};
  channel.send = [](auto, auto, bool, bool) {};
  channel.closed = [] { return false; };
  channel.read_ended = [] { return false; };
  pending::response_t response = std::make_shared<web::Server<web::HTTP>::Response>(web::Request {}, std::move(channel));
  nvhttp::pair_session_t session;
  session.client.uniqueID = "invited-phone";
  remote_connect::connection_source_t source { remote_connect::source_kind_e::overlay, "EasyTier", "100.64.10.7", id };
  ASSERT_EQ(pending::add(std::move(session), "Phone", source, {}, response), pending::add_result_e::added);
  const auto snapshot = pending::snapshot();
  ASSERT_EQ(snapshot.requests.size(), 1u);
  const auto &request = snapshot.requests.front().id;
  EXPECT_FALSE(pending::take({}, id));
  EXPECT_FALSE(pending::take(request, std::string(64, 'b')));
  auto selected = pending::take(request, id);
  ASSERT_TRUE(selected);
  EXPECT_EQ(selected->session.consent.invite_id, id);
  EXPECT_EQ(selected->session.consent.pairing_id, request);
  EXPECT_FALSE(pending::take(request, id));
}

TEST_F(PairingPending, CancellationWaitsForAnAcceptedInviteThenRemovesItsRequest) {
  namespace pending = nvhttp::pairing_pending;
  const std::string id(64, 'a');
  auto &gate = remote_connect::paired_enrollment_mutex();
  {
    std::lock_guard lock { gate };
    test_support::active_pairing_invite = id;
  }
  auto reset = util::fail_guard([&] {
    std::lock_guard lock { gate };
    test_support::active_pairing_invite.clear();
  });
  std::future<void> cancellation;
  web::detail::ResponseChannel channel;
  channel.begin_stream = [&](bool) {
    // The request passed the ID check but is not yet in the queue. Probe from
    // another thread because the enrollment mutex is recursive.
    std::promise<bool> checked;
    auto held = checked.get_future();
    cancellation = std::async(std::launch::async, [&, checked = std::move(checked)]() mutable {
      std::unique_lock lock { gate, std::try_to_lock };
      checked.set_value(!lock.owns_lock());
      if (!lock.owns_lock()) lock.lock();
      test_support::active_pairing_invite.clear();
      nvhttp::cancel_pending_invite(id);
    });
    EXPECT_TRUE(held.get());
  };
  channel.send = [](auto, auto, bool, bool) {};
  channel.closed = [] { return false; };
  channel.read_ended = [] { return false; };
  pending::response_t response = std::make_shared<web::Server<web::HTTP>::Response>(web::Request {}, std::move(channel));
  nvhttp::pair_session_t session;
  session.client.uniqueID = "active-client";
  remote_connect::connection_source_t source { remote_connect::source_kind_e::overlay, "EasyTier", "100.64.10.7", id };
  ASSERT_EQ(pending::add(std::move(session), "Phone", source, {}, response), pending::add_result_e::added);
  ASSERT_TRUE(cancellation.valid());
  cancellation.get();
  EXPECT_TRUE(pending::snapshot().requests.empty());
}
#endif

TEST_F(PairingPending, AnInviteWithdrawnAfterLookupCannotEnterThePinQueue) {
  namespace pending = nvhttp::pairing_pending;
  nvhttp::pair_session_t session;
  session.client.uniqueID = "late-client";
  remote_connect::connection_source_t source { remote_connect::source_kind_e::overlay, "EasyTier", "100.64.10.7", std::string(64, 'a') };
  nvhttp::cancel_pending_invite(source.invite_id);
  bool deferred = false;
  web::detail::ResponseChannel channel;
  channel.begin_stream = [&](bool) { deferred = true; };
  channel.send = [](auto, auto, bool, bool) {};
  channel.closed = [] { return false; };
  channel.read_ended = [] { return false; };
  pending::response_t response = std::make_shared<web::Server<web::HTTP>::Response>(web::Request {}, std::move(channel));
  EXPECT_EQ(pending::add(std::move(session), "Phone", source, {}, response), pending::add_result_e::superseded);
  EXPECT_FALSE(deferred);
  EXPECT_TRUE(pending::snapshot().requests.empty());
}

TEST_F(PairingPending, ListsSanitisesAndPinsOneRequest) {
  std::string device_name = "  Living";
  device_name.push_back('\x01');
  device_name += "Room  ";
  auto &pair = startPair("client-one", device_name);
  ASSERT_TRUE(waitForPendingCount(1));

  const auto [status, body] = getPending();
  EXPECT_EQ(status, "200 OK");
  EXPECT_EQ(body["pending"], true);
  ASSERT_EQ(body["requests"].size(), 1);
  const auto &request = body["requests"][0];
  EXPECT_NE(request["id"].get<std::string>(), "client-one");
  EXPECT_EQ(request["id"].get<std::string>().size(), 36);
  EXPECT_EQ(request["device_name"], "Living Room");
  EXPECT_EQ(request["source"]["kind"], "unknown");  // Loopback is not a physical LAN.
  EXPECT_FALSE(request["source"].contains("ip"));
  const auto old_config = config::sunshine.config_file;
  auto restore = util::fail_guard([&] { config::sunshine.config_file = old_config; });
  config::sunshine.config_file = (directory / "sunshine.conf").string();
  ASSERT_TRUE(confighttp::local_auth_token::initialize());
  std::string token;
  std::ifstream(directory / "local-auth.token") >> token;
  ASSERT_EQ(token.size(), 64u);
  const auto panel = api()->request("GET", "/api/pairing/pending", "", { { "X-Sunshine-Local-Token", token } });
  ASSERT_EQ(panel->status_code, "200 OK");
  const auto panel_body = nlohmann::json::parse(panel->content.string());
  EXPECT_EQ(panel_body["requests"][0]["source"]["ip"], "127.0.0.1");
  EXPECT_GT(request["started_at"].get<std::int64_t>(), 0);
  EXPECT_GT(request["expires_at"].get<std::int64_t>(), request["started_at"].get<std::int64_t>());

  // A regular PIN request cannot be promoted by supplying an invitation ID.
  EXPECT_FALSE(nvhttp::pin_for_pending_request(
    request["id"].get<std::string>(), "1234", "Living Room", std::string(64, 'a')));
  EXPECT_TRUE(nvhttp::pin_for_pending_request(
    request["id"].get<std::string>(), "1234", "Living Room"));
  expectPairStatus(pair, 200);

  const auto [empty_status, empty_body] = getPending();
  EXPECT_EQ(empty_status, "200 OK");
  EXPECT_EQ(empty_body["pending"], false);
  EXPECT_TRUE(empty_body["requests"].empty());
}

TEST_F(PairingPending, DisconnectedPinWaitCanRetryWithoutLosingAnotherRequest) {
  auto &other = startPair("other", "Other");
  ASSERT_TRUE(waitForPendingCount(1));
  const auto other_id = nvhttp::get_pending_pair_requests().requests.front().id;
  boost::asio::io_context context;
  boost::asio::ip::tcp::socket socket(context);
  startSocketPair(socket);
  ASSERT_TRUE(waitForPendingCount(2));
  const auto old = nvhttp::get_pending_pair_requests().requests.back().id;
  socket.set_option(boost::asio::socket_base::linger(true, 0));
  socket.close();
  ASSERT_TRUE(waitForPendingCount(1, 2s));
  auto &retried = startPair("retry", "Phone");
  ASSERT_TRUE(waitForPendingCount(2));
  EXPECT_FALSE(nvhttp::pin_for_pending_request(old, "1234", "Phone"));
  const auto fresh = nvhttp::get_pending_pair_requests().requests.back().id;
  EXPECT_TRUE(nvhttp::pin_for_pending_request(fresh, "1234", "Phone"));
  expectPairStatus(retried, 200);
  EXPECT_TRUE(nvhttp::reject_pending_pair_request(other_id));
  expectPairStatus(other, 403);
}

TEST_F(PairingPending, ResetClearsTrayWithoutPollingThePendingList) {
  task_pool.start(1);
  auto stop_pool = util::fail_guard([]() {
    task_pool.stop();
    task_pool.join();
  });
  boost::asio::io_context context;
  boost::asio::ip::tcp::socket socket(context);
  startSocketPair(socket);
  ASSERT_TRUE(waitForPendingCount(1));
  ASSERT_TRUE(tray_state::get().pairing_pending);
  socket.set_option(boost::asio::socket_base::linger(true, 0));
  socket.close();
  const auto deadline = std::chrono::steady_clock::now() + 3s;
  while (tray_state::get().pairing_pending && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(10ms);
  }
  ASSERT_FALSE(tray_state::get().pairing_pending);
  EXPECT_TRUE(nvhttp::get_pending_pair_requests().requests.empty());
  // A stale protocol session would still accept a follow-up by uniqueid.
  web::Client<web::HTTP> client("127.0.0.1:" + std::to_string(pair_port), false);
  const auto result = client.request("GET", "/pair?uniqueid=retry&clientchallenge=00");
  EXPECT_NE(result->content.string().find("Invalid uniqueid"), std::string::npos);
}

TEST_F(PairingPending, HttpHalfCloseStillReceivesThePinResponse) {
  boost::asio::io_context context;
  boost::asio::ip::tcp::socket socket(context);
  startSocketPair(socket);
  socket.shutdown(boost::asio::ip::tcp::socket::shutdown_send);
  ASSERT_TRUE(waitForPendingCount(1));
  const auto pending = nvhttp::get_pending_pair_requests();
  ASSERT_EQ(pending.requests.size(), 1u);
  ASSERT_TRUE(waitForReadEnd(pending.requests.front().id));
  expectPinXml(socket, pending.requests.front().id);
}

TEST_F(PairingPending, PipelinedInputDoesNotCancelTheFirstReply) {
  const std::string next = "GET /serverinfo HTTP/1.1\r\nHost: localhost\r\n\r\n";
  for (const bool together : { true, false }) {
    boost::asio::io_context context;
    boost::asio::ip::tcp::socket socket(context);
    startSocketPair(socket, together ? next : "", together ? "combined" : "separate");
    ASSERT_TRUE(waitForPendingCount(1));
    const auto id = nvhttp::get_pending_pair_requests().requests.front().id;
    if (!together) boost::asio::write(socket, boost::asio::buffer(next));
    socket.shutdown(boost::asio::ip::tcp::socket::shutdown_send);
    ASSERT_TRUE(waitForReadEnd(id));
    expectPinXml(socket, id);
  }
}

TEST_F(PairingPending, RateLimitedRetryPreservesTheHalfClosedRequest) {
  // Exercise the queue's creation limit independently of the outer attempt limit.
  auto restore = util::fail_guard([previous = config::nvhttp.pair_max_attempts] {
    config::nvhttp.pair_max_attempts = previous;
  });
  config::nvhttp.pair_max_attempts = 0;
  for (int i = 0; i < 11; ++i) {
    auto &pair = startPair("prior-" + std::to_string(i), "Prior");
    ASSERT_TRUE(waitForPendingCount(1));
    ASSERT_TRUE(nvhttp::reject_pending_pair_request(nvhttp::get_pending_pair_requests().requests.front().id));
    expectPairStatus(pair, 403);
  }
  boost::asio::io_context context;
  boost::asio::ip::tcp::socket socket(context);
  startSocketPair(socket);
  socket.shutdown(boost::asio::ip::tcp::socket::shutdown_send);
  ASSERT_TRUE(waitForPendingCount(1));
  const auto original = nvhttp::get_pending_pair_requests();
  const auto id = original.requests.front().id;
  ASSERT_TRUE(waitForReadEnd(id));
  auto &retry = startPair("retry", "Replacement");
  expectPairStatus(retry, 429);
  const auto pending = nvhttp::get_pending_pair_requests();
  ASSERT_EQ(pending.requests.size(), 1u);
  EXPECT_EQ(pending.generation, original.generation);
  EXPECT_EQ(pending.requests.front().id, id);
  EXPECT_EQ(pending.requests.front().device_name, "Phone");
  expectPinXml(socket, id);
}

TEST_F(PairingPending, GracefulCloseAllowsSameClientToRetryWithANewRequestId) {
  boost::asio::io_context context;
  boost::asio::ip::tcp::socket socket(context);
  startSocketPair(socket);
  ASSERT_TRUE(waitForPendingCount(1));
  const auto old = nvhttp::get_pending_pair_requests().requests.front().id;
  socket.shutdown(boost::asio::ip::tcp::socket::shutdown_send);
  ASSERT_TRUE(waitForReadEnd(old));
  socket.close();
  auto &retried = startPair("retry", "Phone");
  const auto deadline = std::chrono::steady_clock::now() + 2s;
  while (std::chrono::steady_clock::now() < deadline) {
    const auto pending = nvhttp::get_pending_pair_requests();
    if (pending.requests.size() == 1 && pending.requests.front().id != old) break;
    std::this_thread::sleep_for(10ms);
  }
  EXPECT_FALSE(nvhttp::pin_for_pending_request(old, "1234", "Phone"));
  const auto pending = nvhttp::get_pending_pair_requests();
  ASSERT_EQ(pending.requests.size(), 1u);
  ASSERT_TRUE(nvhttp::pin_for_pending_request(pending.requests.front().id, "1234", "Phone"));
  expectPairStatus(retried, 200);
}

TEST_F(PairingPending, FreshAttemptUidRetiresOnlyTheSamePeersAbandonedPinWait) {
  boost::asio::io_context context;
  boost::asio::ip::tcp::socket first(context), other(context);
  startSocketPair(first, {}, "old");
  ASSERT_TRUE(waitForPendingCount(1));
  const auto old_id = nvhttp::get_pending_pair_requests().requests.front().id;
  first.shutdown(boost::asio::ip::tcp::socket::shutdown_send);
  ASSERT_TRUE(waitForReadEnd(old_id));
  first.close();

  // A different certificate on the same address with the same name must survive.
  startSocketPair(other, {}, "other", "3001");
  ASSERT_TRUE(waitForPendingCount(2));
  const auto before = nvhttp::get_pending_pair_requests();
  const auto other_id = before.requests.back().id;
  other.shutdown(boost::asio::ip::tcp::socket::shutdown_send);
  ASSERT_TRUE(waitForReadEnd(other_id));

  auto &retry = startPair("new", "Phone");
  ASSERT_TRUE(nvhttp::wait_for_pending_pair_change(before.generation, 2s));
  const auto after = nvhttp::get_pending_pair_requests();
  ASSERT_EQ(after.requests.size(), 2u);
  EXPECT_FALSE(nvhttp::pin_for_pending_request(old_id, "1234", "Old"));
  EXPECT_EQ(after.requests.front().id, other_id);
  ASSERT_TRUE(nvhttp::pin_for_pending_request(after.requests.back().id, "1234", "Phone"));
  expectPairStatus(retry, 200);
  expectPinXml(other, other_id);
}

TEST_F(PairingPending, FreshUidDoesNotChooseBetweenTwoHalfClosedRequestsWithTheSameCertificate) {
  boost::asio::io_context context;
  boost::asio::ip::tcp::socket first(context), second(context);
  startSocketPair(first, {}, "first");
  ASSERT_TRUE(waitForPendingCount(1));
  const auto first_id = nvhttp::get_pending_pair_requests().requests.front().id;
  startSocketPair(second, {}, "second");
  ASSERT_TRUE(waitForPendingCount(2));
  const auto second_id = nvhttp::get_pending_pair_requests().requests.back().id;
  first.shutdown(boost::asio::ip::tcp::socket::shutdown_send);
  second.shutdown(boost::asio::ip::tcp::socket::shutdown_send);
  ASSERT_TRUE(waitForReadEnd(first_id));
  ASSERT_TRUE(waitForReadEnd(second_id));
  auto &third = startPair("third", "Phone");
  ASSERT_TRUE(waitForPendingCount(3));
  ASSERT_TRUE(nvhttp::reject_pending_pair_request(nvhttp::get_pending_pair_requests().requests.back().id));
  expectPairStatus(third, 403);
  expectPinXml(first, first_id);
  expectPinXml(second, second_id);
}

TEST_F(PairingPending, ExpiresWithTheSessionTimeout) {
  nvhttp::set_pending_pair_timeout_for_test(200ms);
  auto &pair = startPair("client-expire", "Expiring client");
  ASSERT_TRUE(waitForPendingCount(1));
  std::this_thread::sleep_for(450ms);

  const auto [status, body] = getPending();
  EXPECT_EQ(status, "200 OK");
  EXPECT_EQ(body["pending"], false);
  EXPECT_TRUE(body["requests"].empty());
  expectPairStatus(pair, 408);
}

TEST_F(PairingPending, MultipleRequestsAndRejection) {
  auto &first = startPair("client-first", "First client");
  ASSERT_TRUE(waitForPendingCount(1));
  const auto first_id = nvhttp::get_pending_pair_requests().requests[0].id;

  auto &second = startPair("client-second", "Second client");
  ASSERT_TRUE(waitForPendingCount(2));
  const auto snapshot = nvhttp::get_pending_pair_requests();
  ASSERT_EQ(snapshot.requests.size(), 2);
  EXPECT_EQ(snapshot.requests[0].id, first_id);
  EXPECT_EQ(snapshot.requests[1].device_name, "Second client");

  const auto delete_response = deletePending(snapshot.requests[1].id);
  EXPECT_EQ(delete_response->status_code, "200 OK");
  expectPairStatus(second, 403);

  const auto [status, body] = getPending();
  EXPECT_EQ(status, "200 OK");
  ASSERT_EQ(body["requests"].size(), 1);
  EXPECT_EQ(body["requests"][0]["id"], first_id);

  EXPECT_TRUE(nvhttp::pin_for_pending_request(first_id, "4321", "First client"));
  expectPairStatus(first, 200);
}

TEST_F(PairingPending, ASecondGetServerCertCannotReplaceAHandshakeAfterPin) {
  auto &first = startPair("shared", "Phone A");
  ASSERT_TRUE(waitForPendingCount(1));
  const auto id = nvhttp::get_pending_pair_requests().requests.front().id;
  expectPairStatus(startPair("shared", "Phone B"), 409);
  ASSERT_TRUE(nvhttp::pin_for_pending_request(id, "1234", "Phone A"));
  expectPairStatus(first, 200);
  expectPairStatus(startPair("shared", "Phone B"), 409);
  EXPECT_TRUE(nvhttp::get_pending_pair_requests().requests.empty());

  // The first handshake is still there, and a terminal phase error releases its UID.
  web::Client<web::HTTP> client("127.0.0.1:" + std::to_string(pair_port), false);
  const auto response = client.request("GET", "/pair?uniqueid=shared&serverchallengeresp=00");
  EXPECT_NE(response->content.string().find("Out of order call to serverchallengeresp"), std::string::npos);
  auto &next = startPair("shared", "Phone B");
  ASSERT_TRUE(waitForPendingCount(1));
  ASSERT_TRUE(nvhttp::reject_pending_pair_request(nvhttp::get_pending_pair_requests().requests.front().id));
  expectPairStatus(next, 403);
}

TEST_F(PairingPending, AbandonedHandshakeExpiresIndependentlyOfThePinWait) {
  nvhttp::set_pair_handshake_timeout_for_test(100ms);
  auto &first = startPair("abandoned", "Phone A");
  ASSERT_TRUE(waitForPendingCount(1));
  ASSERT_TRUE(nvhttp::pin_for_pending_request(nvhttp::get_pending_pair_requests().requests.front().id, "1234", "Phone A"));
  expectPairStatus(first, 200);
  auto &other = startPair("different", "Phone B");
  ASSERT_TRUE(waitForPendingCount(1));
  const auto other_id = nvhttp::get_pending_pair_requests().requests.front().id;
  std::this_thread::sleep_for(150ms);
  auto &retry = startPair("abandoned", "Phone A");
  ASSERT_TRUE(waitForPendingCount(2));
  ASSERT_TRUE(nvhttp::pin_for_pending_request(other_id, "5678", "Phone B"));
  expectPairStatus(other, 200);
  ASSERT_TRUE(nvhttp::reject_pending_pair_request(nvhttp::get_pending_pair_requests().requests.front().id));
  expectPairStatus(retry, 403);
}

TEST_F(PairingPending, PinWithoutIdTargetsOldest) {
  auto &first = startPair("legacy-first", "Legacy first");
  ASSERT_TRUE(waitForPendingCount(1));
  const auto first_id = nvhttp::get_pending_pair_requests().requests[0].id;
  auto &second = startPair("legacy-second", "Legacy second");
  ASSERT_TRUE(waitForPendingCount(2));

  EXPECT_TRUE(nvhttp::pin_for_pending_request({}, "2468", "Legacy first"));
  expectPairStatus(first, 200);

  const auto snapshot = nvhttp::get_pending_pair_requests();
  ASSERT_EQ(snapshot.requests.size(), 1);
  EXPECT_NE(snapshot.requests[0].id, first_id);
  nvhttp::reject_pending_pair_request(snapshot.requests[0].id);
  expectPairStatus(second, 403);
}

TEST_F(PairingPending, LongPollReturnsOnChangeAndHonoursTimeout) {
  auto &first = startPair("poll-first", "Poll first");
  ASSERT_TRUE(waitForPendingCount(1));
  const auto generation = nvhttp::get_pending_pair_requests().generation;

  auto changed = std::async(std::launch::async, [this, generation] {
    auto client = api(10);
    const auto started = std::chrono::steady_clock::now();
    const auto response = client->request(
      "GET", "/api/pairing/pending?wait=5&since=" + std::to_string(generation), "", credentials());
    const auto elapsed = std::chrono::steady_clock::now() - started;
    return std::make_tuple(
      response->status_code,
      nlohmann::json::parse(response->content.string()),
      elapsed);
  });

  std::this_thread::sleep_for(150ms);
  auto &second = startPair("poll-second", "Poll second");
  ASSERT_TRUE(waitForPendingCount(2));

  ASSERT_EQ(changed.wait_for(3s), std::future_status::ready);
  const auto [status, body, elapsed] = changed.get();
  EXPECT_EQ(status, "200 OK");
  EXPECT_EQ(body["pending"], true);
  EXPECT_EQ(body["requests"].size(), 2);
  EXPECT_LT(elapsed, 2s);

  const auto timeout_generation = body["generation"].get<std::uint64_t>();
  const auto started = std::chrono::steady_clock::now();
  const auto [timeout_status, timeout_body] = getPending(
    "?wait=1&since=" + std::to_string(timeout_generation), 5);
  const auto timeout_elapsed = std::chrono::steady_clock::now() - started;
  EXPECT_EQ(timeout_status, "200 OK");
  EXPECT_EQ(timeout_body["requests"].size(), 2);
  EXPECT_GE(timeout_elapsed, 700ms);
  EXPECT_LT(timeout_elapsed, 2500ms);

  for (const auto &request : nvhttp::get_pending_pair_requests().requests) {
    nvhttp::reject_pending_pair_request(request.id);
  }
  expectPairStatus(first, 403);
  expectPairStatus(second, 403);
}

TEST_F(PairingPending, RateLimitsPendingPerSourceIp) {
  std::vector<PairRequest *> pairs;
  for (int index = 0; index < 4; ++index) {
    pairs.push_back(&startPair("rate-" + std::to_string(index), "Rate " + std::to_string(index)));
  }
  ASSERT_TRUE(waitForPendingCount(4));

  auto &rejected = startPair("rate-rejected", "Rate rejected");
  expectPairStatus(rejected, 429);
  EXPECT_EQ(nvhttp::get_pending_pair_requests().requests.size(), 4);

  for (const auto &request : nvhttp::get_pending_pair_requests().requests) {
    nvhttp::reject_pending_pair_request(request.id);
  }
  for (auto *pair : pairs) {
    expectPairStatus(*pair, 403);
  }
}

TEST_F(PairingPending, RequiresAuthenticationAndRejectsCrossSiteReads) {
  config::sunshine.username.clear();
  {
    auto client = api();
    const auto response = client->request("GET", "/api/pairing/pending");
    EXPECT_EQ(response->status_code, "401 Unauthorized");
  }

  config::sunshine.username = "pairing-pending-test";
  auto client = api();
  const auto response = client->request(
    "GET", "/api/pairing/pending", "", { { "Origin", "https://evil.example" } });
  EXPECT_EQ(response->status_code, "403 Forbidden");
  EXPECT_EQ(nlohmann::json::parse(response->content.string())["error"], "Cross-site request denied");
}

TEST_F(PairingPending, OverlaySourceSharesTheProviderButOnlyThePanelGetsTheAddress) {
  const remote_connect::connection_source_t source { remote_connect::source_kind_e::overlay, "Other", "100.64.10.7", "invite" };
  const auto browser = confighttp::pairing::connection_source_json(source, false);
  EXPECT_EQ(browser, (nlohmann::json { { "kind", "overlay" }, { "provider", "Other" }, { "invited", true } }));
  const auto panel = confighttp::pairing::connection_source_json(source, true);
  EXPECT_EQ(panel["ip"], source.address);
}

TEST_F(PairingPending, ValidatesPinRequestAndOptionalId) {
  confighttp::pairing::pin_request_t request {
    .pin = "1234",
    .name = "Living Room",
    .id = "01234567-89ab-cdef-0123-456789abcdef",
  };
  EXPECT_TRUE(confighttp::pairing::validate_pin_request(request).empty());

  request.id = "bad id";
  EXPECT_EQ(
    confighttp::pairing::validate_pin_request(request),
    "id must be 1-64 characters of [A-Za-z0-9_-]");

  request.id = std::string(65, 'a');
  EXPECT_EQ(
    confighttp::pairing::validate_pin_request(request),
    "id must be 1-64 characters of [A-Za-z0-9_-]");

  request.id.clear();
  request.pin = "12";
  EXPECT_EQ(confighttp::pairing::validate_pin_request(request), "PIN must be 4-8 digits");

  request.pin = "1234";
  request.name.clear();
  EXPECT_EQ(
    confighttp::pairing::validate_pin_request(request),
    "Client name must be 1-256 characters");
}

// The standard Moonlight exchange (macOS Enhanced among the clients) names the device with devicename; the Foundation extension uses clientname.
TEST_F(PairingPending, DevicenameNamesThePendingRequest) {
  startPair("client-devicename", "macos-test-host.local", "devicename");
  ASSERT_TRUE(waitForPendingCount(1));
  const auto [status, body] = getPending();
  ASSERT_EQ(body["requests"].size(), 1);
  EXPECT_EQ(body["requests"][0]["device_name"], "macos-test-host.local");
}

TEST_F(PairingPending, LegacyQueryCasingAndEncodedDeviceNameSurvivePairing) {
  const std::string name = "TV + 手机 & %2F";
  auto &pair = startPair("mixed-case", name, "ClientName");
  ASSERT_TRUE(waitForPendingCount(1));
  const auto [status, body] = getPending();
  ASSERT_EQ(status, "200 OK");
  ASSERT_EQ(body["requests"].size(), 1u);
  const auto &request = body["requests"][0];
  EXPECT_EQ(request["device_name"], name);
  ASSERT_TRUE(nvhttp::reject_pending_pair_request(request["id"].get<std::string>()));
  expectPairStatus(pair, 403);
}

TEST_F(PairingPending, TheSharedMoonlightDevicenameNamesNothing) {
  startPair("client-roth", "roth", "devicename");
  ASSERT_TRUE(waitForPendingCount(1));
  const auto [status, body] = getPending();
  ASSERT_EQ(body["requests"].size(), 1);
  EXPECT_EQ(body["requests"][0]["device_name"], "Named Zako");
}

TEST_F(PairingPending, ClientnameWinsOverDevicename) {
  auto client = std::make_unique<web::Client<web::HTTP>>("127.0.0.1:" + std::to_string(pair_port), false);
  client->config.timeout = 10;
  auto request = std::async(std::launch::async, [client = std::move(client)]() {
    return client->request("GET", "/pair?uniqueid=both&clientcert=3000&salt=00112233445566778899aabbccddeeff&phrase=getservercert&devicename=roth&clientname=Living%20room");
  });
  ASSERT_TRUE(waitForPendingCount(1));
  const auto [status, body] = getPending();
  ASSERT_EQ(body["requests"].size(), 1);
  EXPECT_EQ(body["requests"][0]["device_name"], "Living room");
  nvhttp::reject_pending_pair_request(body["requests"][0]["id"].get<std::string>());
  request.wait_for(5s);
}

TEST_F(PairingPending, PairingTheSameCertificateAgainKeepsOneEntryAndItsUuid) {
  const auto saved_state = config::nvhttp.file_state;
  config::nvhttp.file_state = (directory / "state.json").string();
  std::ofstream(config::nvhttp.file_state) << R"({"root":{"uniqueid":"dedupe","named_devices":[]}})";
  nvhttp::pairing::load_state();
  auto restore = util::fail_guard([&]() {
    nvhttp::erase_all_clients();
    config::nvhttp.file_state = saved_state;
  });

  const auto certificate = crypto::gen_creds("re-paired client", 2048).x509;
  nvhttp::add_paired_client_for_test("Named Zako", certificate, {});
  ASSERT_EQ(nvhttp::get_all_clients().size(), 1U);
  const auto uuid = nvhttp::get_all_clients().at(0).at("uuid").get<std::string>();

  client_family::record_t mac;
  mac.family = client_family::family_e::moonlight_macos_enhanced;
  mac.os = "macos";
  mac.last_seen = 1762243200;
  nvhttp::add_paired_client_for_test("Living room", certificate, mac);
  ASSERT_EQ(nvhttp::get_all_clients().size(), 1U);
  EXPECT_EQ(nvhttp::get_all_clients().at(0).at("uuid"), uuid);
  EXPECT_EQ(nvhttp::get_all_clients().at(0).at("name"), "Living room");
  EXPECT_EQ(nvhttp::get_all_clients().at(0).at("family"), "moonlight-macos-enhanced");
  nvhttp::pairing::load_state();
  EXPECT_TRUE(nvhttp::is_client_enabled(uuid));

  // A pairing that observed nothing about the family does not erase what the entry already knows.
  nvhttp::add_paired_client_for_test("Living room", certificate, {});
  ASSERT_EQ(nvhttp::get_all_clients().size(), 1U);
  EXPECT_EQ(nvhttp::get_all_clients().at(0).at("family"), "moonlight-macos-enhanced");

  // Another certificate is another device.
  nvhttp::add_paired_client_for_test("Phone", "CERT-B", {});
  EXPECT_EQ(nvhttp::get_all_clients().size(), 2U);
}

TEST(PairingStateCompat, AReleasedStateFileLoadsEveryNamedDevice) {
  const auto root = fs::path(__FILE__).parent_path().parent_path() / "fixtures" / "config_upgrade";
  for (const char *era : { "2026.1031", "2026.1112" }) {
    SCOPED_TRACE(era);
    const auto source = root / era / "sunshine_state.json";
    // One file per process: this test is built into test_sunshine and into pairing_pending_unit_tests, and ctest -j runs them side by side.
    const auto copy = fs::temp_directory_path() / ("sunshine-state-upgrade-" + std::string(era) + "-" + std::to_string(test_support::process_id()) + ".json");
    std::error_code ignored;
    fs::copy_file(source, copy, fs::copy_options::overwrite_existing, ignored);
    ASSERT_FALSE(ignored) << source;

    const auto saved_state = config::nvhttp.file_state;
    config::nvhttp.file_state = copy.string();
    auto restore = util::fail_guard([&]() {
      nvhttp::erase_all_clients();
      config::nvhttp.file_state = saved_state;
      std::error_code remove_error;
      fs::remove(copy, remove_error);
    });

    nvhttp::pairing::load_state();
    const auto clients = nvhttp::get_all_clients();
    ASSERT_EQ(clients.size(), 2U);
    EXPECT_EQ(clients[0]["name"], "Tablet");
    EXPECT_EQ(clients[0]["uuid"], "8f14e45f-ceea-467a-9e4a-2b1f6f0a1c11");
    EXPECT_TRUE(clients[0]["enabled"]);
    EXPECT_EQ(clients[0]["lastSessionEnded"], 1700000000);
    // The family was added after these releases; an old entry keeps its identity
    // and reads as unknown until a later pairing observes one.
    EXPECT_EQ(clients[0]["family"], "unknown");
    EXPECT_TRUE(clients[0]["version"].is_null());
    EXPECT_TRUE(clients[0]["os"].is_null());
    EXPECT_EQ(clients[1]["name"], "Phone");
    EXPECT_FALSE(clients[1]["enabled"]);
    EXPECT_EQ(clients[1]["lastSessionEnded"], 1700000200);
    EXPECT_EQ(clients[1]["family"], "unknown");
    EXPECT_TRUE(clients[1]["version"].is_null());
  }
}
