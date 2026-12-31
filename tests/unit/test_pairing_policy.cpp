#include <atomic>
#include <filesystem>
#include <fstream>
#include <future>
#include <thread>
#include <boost/asio/ssl.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http.hpp>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "src/config.h"
#include "src/crypto.h"
#include "src/httpcommon.h"
#include "src/http/server.h"
#include "src/nvhttp.h"
#include "src/nvhttp/pairing.h"
#include "src/uuid.h"

namespace {
  class PairingPolicy: public testing::Test {
  protected:
    std::filesystem::path directory;
    std::string original_state;
    std::string original_id;
    bool original_fresh;
    crypto::creds_t first;
    crypto::creds_t second;

    void SetUp() override {
      directory = std::filesystem::temp_directory_path() / ("sunshine-pairing-policy-" + uuid_util::uuid_t::generate().string());
      std::filesystem::create_directories(directory);
      original_state = config::nvhttp.file_state;
      original_id = http::unique_id;
      original_fresh = config::sunshine.flags[config::flag::FRESH_STATE];
      config::sunshine.flags[config::flag::FRESH_STATE] = false;
      config::nvhttp.file_state = (directory / "state.json").string();
      first = crypto::gen_creds("policy-first", 2048);
      second = crypto::gen_creds("policy-second", 2048);
      // Deliberately omit enabled to exercise old state-file migration.
      const nlohmann::json state {
        { "other_state", "retained" },
        { "root", { { "uniqueid", "policy-host" }, { "named_devices", nlohmann::json::array({
          { { "uuid", "first" }, { "name", "Same display name" }, { "cert", first.x509 } },
          { { "uuid", "second" }, { "name", "Same display name" }, { "cert", second.x509 } },
        }) } } },
      };
      std::ofstream(config::nvhttp.file_state) << state;
      nvhttp::pairing::load_state();
    }

    void TearDown() override {
      config::nvhttp.file_state = (directory / "state.json").string();
      std::ofstream(config::nvhttp.file_state) << R"({"root":{"uniqueid":"empty","named_devices":[]}})";
      nvhttp::pairing::load_state();
      config::nvhttp.file_state = original_state;
      config::sunshine.flags[config::flag::FRESH_STATE] = original_fresh;
      http::unique_id = original_id;
      std::error_code ignored;
      std::filesystem::remove_all(directory, ignored);
    }
  };
}

TEST_F(PairingPolicy, DisabledCertificateIsDeniedInBothVerificationModesAndAfterReload) {
  auto certificate = crypto::x509(first.x509);
  auto other = crypto::x509(second.x509);
  const auto authorization = nvhttp::pairing::session_authorization(certificate.get());
  ASSERT_FALSE(authorization.expired());
  ASSERT_TRUE(nvhttp::is_client_enabled("first"));
  ASSERT_EQ(nvhttp::pairing::verify_client_certificate(certificate.get(), false), nullptr);
  ASSERT_TRUE(nvhttp::set_client_enabled("first", false));
  EXPECT_TRUE(authorization.expired());
  EXPECT_TRUE(nvhttp::pairing::session_authorization(certificate.get()).expired());
  EXPECT_NE(nvhttp::pairing::verify_client_certificate(certificate.get(), false), nullptr);
  EXPECT_NE(nvhttp::pairing::verify_client_certificate(certificate.get(), true), nullptr);
  EXPECT_TRUE(nvhttp::pairing::client_uuid_for_cert(certificate.get()).empty());
  EXPECT_EQ(nvhttp::pairing::verify_client_certificate(other.get(), false), nullptr);
  EXPECT_EQ(nvhttp::get_all_clients().size(), 2U);
  nvhttp::pairing::load_state();
  EXPECT_FALSE(nvhttp::is_client_enabled("first"));
  EXPECT_TRUE(nvhttp::is_client_enabled("second"));
  EXPECT_NE(nvhttp::pairing::verify_client_certificate(certificate.get(), true), nullptr);
  ASSERT_TRUE(nvhttp::set_client_enabled("first", true));
  EXPECT_TRUE(authorization.expired());
  EXPECT_FALSE(nvhttp::pairing::session_authorization(certificate.get()).expired());
  EXPECT_EQ(nvhttp::pairing::verify_client_certificate(certificate.get(), false), nullptr);
  EXPECT_EQ(nvhttp::pairing::client_uuid_for_cert(certificate.get()), "first");
  std::ifstream file(config::nvhttp.file_state);
  EXPECT_EQ(nlohmann::json::parse(file).at("other_state"), "retained");
}

TEST_F(PairingPolicy, FailedPersistenceDoesNotReportSuccessOrChangeTrust) {
  auto certificate = crypto::x509(first.x509);
  const auto authorization = nvhttp::pairing::session_authorization("first");
  ASSERT_FALSE(authorization.expired());
  config::nvhttp.file_state = directory.string();
  EXPECT_FALSE(nvhttp::set_client_enabled("first", false));
  EXPECT_FALSE(authorization.expired());
  EXPECT_TRUE(nvhttp::is_client_enabled("first"));
  EXPECT_EQ(nvhttp::pairing::verify_client_certificate(certificate.get(), false), nullptr);
  EXPECT_FALSE(nvhttp::set_client_enabled("unknown", false));
}

TEST_F(PairingPolicy, FailedUnpairPersistencePutsTheClientBackAndReportsFailure) {
  auto certificate = crypto::x509(first.x509);
  const auto session = nvhttp::pairing::session_authorization("first");
  const auto other_session = nvhttp::pairing::session_authorization("second");
  ASSERT_FALSE(session.expired());
  ASSERT_FALSE(other_session.expired());
  // A directory at the temp-file path makes every save fail after the existing
  // state file was read: exactly the write-failure branch of unpair_client.
  std::filesystem::create_directories(directory / "state.json.tmp");
  EXPECT_EQ(nvhttp::unpair_client("first"), -1);
  EXPECT_TRUE(nvhttp::is_client_enabled("first"));
  EXPECT_FALSE(session.expired());
  EXPECT_EQ(nvhttp::pairing::verify_client_certificate(certificate.get(), false), nullptr);
  EXPECT_FALSE(other_session.expired());
  EXPECT_EQ(nvhttp::get_all_clients().size(), 2U);
  // The original state file is untouched and still holds both clients.
  {
    std::ifstream file(config::nvhttp.file_state);
    const auto state = nlohmann::json::parse(file);
    EXPECT_EQ(state.at("root").at("named_devices").size(), 2U);
  }
  // An unknown client still reports "not found" and changes nothing.
  EXPECT_EQ(nvhttp::unpair_client("unknown"), 0);
  EXPECT_TRUE(nvhttp::is_client_enabled("first"));
  EXPECT_FALSE(session.expired());
  EXPECT_EQ(nvhttp::get_all_clients().size(), 2U);
}

TEST_F(PairingPolicy, FailedUnpairAllKeepsClientsAndSessionsUntilRetrySucceeds) {
  auto certificate = crypto::x509(first.x509);
  const auto first_session = nvhttp::pairing::session_authorization("first");
  const auto second_session = nvhttp::pairing::session_authorization("second");
  std::filesystem::create_directories(directory / "state.json.tmp");
  EXPECT_FALSE(nvhttp::erase_all_clients());
  EXPECT_TRUE(nvhttp::is_client_enabled("first"));
  EXPECT_TRUE(nvhttp::is_client_enabled("second"));
  EXPECT_FALSE(first_session.expired());
  EXPECT_FALSE(second_session.expired());
  EXPECT_EQ(nvhttp::pairing::verify_client_certificate(certificate.get(), false), nullptr);
  EXPECT_EQ(nlohmann::json::parse(std::ifstream(config::nvhttp.file_state)).at("root").at("named_devices").size(), 2U);

  std::filesystem::remove(directory / "state.json.tmp");
  ASSERT_TRUE(nvhttp::erase_all_clients());
  EXPECT_TRUE(first_session.expired());
  EXPECT_TRUE(second_session.expired());
  nvhttp::pairing::load_state();
  EXPECT_TRUE(nvhttp::get_all_clients().empty());
  EXPECT_EQ(nlohmann::json::parse(std::ifstream(config::nvhttp.file_state)).at("other_state"), "retained");
}

TEST_F(PairingPolicy, UnpairAllRepairsCorruptStateOnlyWhenReplacementSucceeds) {
  const auto session = nvhttp::pairing::session_authorization("first");
  const auto host_id = http::unique_id;
  std::ofstream(config::nvhttp.file_state) << "{";
  std::filesystem::create_directories(directory / "state.json.tmp");
  EXPECT_FALSE(nvhttp::erase_all_clients());
  EXPECT_FALSE(session.expired());
  EXPECT_EQ(nvhttp::get_all_clients().size(), 2U);

  std::filesystem::remove(directory / "state.json.tmp");
  ASSERT_TRUE(nvhttp::erase_all_clients());
  EXPECT_TRUE(session.expired());
  nvhttp::pairing::load_state();
  EXPECT_EQ(http::unique_id, host_id);
  EXPECT_TRUE(nvhttp::get_all_clients().empty());
}

TEST_F(PairingPolicy, PairingAgainKeepsAnExistingClientDisabled) {
  ASSERT_TRUE(nvhttp::set_client_enabled("first", false));
  nvhttp::add_paired_client_for_test("First", first.x509, {});
  nvhttp::pairing::load_state();
  EXPECT_FALSE(nvhttp::is_client_enabled("first"));
  EXPECT_TRUE(nvhttp::is_client_enabled("second"));
  EXPECT_EQ(nvhttp::get_all_clients().size(), 2U);
}

TEST_F(PairingPolicy, UnpairKeepsAnotherClientsUnusedInviteConsentWithoutAnActiveSession) {
  nvhttp::add_paired_client_for_test("First", first.x509, {}, { "invite-a", "pending-pin-a" });
  ASSERT_EQ(nvhttp::unpair_client("second"), 1);
  const auto saved = nlohmann::json::parse(std::ifstream(config::nvhttp.file_state)).dump();
  EXPECT_EQ(saved.find("pending-pin-a"), std::string::npos);
  EXPECT_TRUE(nvhttp::consume_invite_consent("first", "another-invite").empty());
  EXPECT_EQ(nvhttp::consume_invite_consent("first", "invite-a"), "pending-pin-a");
  nvhttp::pairing::load_state();
  EXPECT_TRUE(nvhttp::consume_invite_consent("first", "invite-a").empty());
}

TEST_F(PairingPolicy, UnpairPreservesOtherSessionsUntilThoseClientsAreAlsoRemoved) {
  const auto first_session = nvhttp::pairing::session_authorization("first");
  const auto second_session = nvhttp::pairing::session_authorization("second");
  ASSERT_FALSE(first_session.expired());
  ASSERT_FALSE(second_session.expired());

  ASSERT_EQ(nvhttp::unpair_client("first"), 1);
  EXPECT_TRUE(first_session.expired());
  EXPECT_FALSE(second_session.expired());

  nvhttp::erase_all_clients();
  EXPECT_TRUE(second_session.expired());
}

TEST_F(PairingPolicy, CorruptStateDuringUnpairExpiresEveryClearedSession) {
  const auto other_session = nvhttp::pairing::session_authorization("second");
  ASSERT_FALSE(other_session.expired());

  std::ofstream(config::nvhttp.file_state) << "{";
  ASSERT_EQ(nvhttp::unpair_client("first"), 1);
  EXPECT_TRUE(other_session.expired());
  EXPECT_TRUE(nvhttp::get_all_clients().empty());
}

TEST_F(PairingPolicy, MissingStateExpiresSessionsWithoutRecreatingTheFile) {
  const auto session = nvhttp::pairing::session_authorization("first");
  ASSERT_FALSE(session.expired());

  ASSERT_TRUE(std::filesystem::remove(config::nvhttp.file_state));
  nvhttp::pairing::load_state();
  EXPECT_TRUE(session.expired());
  EXPECT_TRUE(nvhttp::get_all_clients().empty());
  EXPECT_FALSE(std::filesystem::exists(config::nvhttp.file_state));
}

TEST_F(PairingPolicy, ReloadExpiresRemovedAndDisabledClients) {
  const auto first_session = nvhttp::pairing::session_authorization("first");
  const auto second_session = nvhttp::pairing::session_authorization("second");
  ASSERT_FALSE(first_session.expired());
  ASSERT_FALSE(second_session.expired());

  auto state = nlohmann::json::parse(std::ifstream(config::nvhttp.file_state));
  auto &devices = state.at("root").at("named_devices");
  devices.erase(devices.begin());
  devices.at(0)["enabled"] = false;
  std::ofstream(config::nvhttp.file_state) << state;
  nvhttp::pairing::load_state();
  EXPECT_TRUE(first_session.expired());
  EXPECT_TRUE(second_session.expired());
  EXPECT_TRUE(nvhttp::pairing::session_authorization("second").expired());
}

TEST_F(PairingPolicy, ReloadExpiresReplacedCertificatesAndKeepsEquivalentOnes) {
  nvhttp::add_paired_client_for_test("First", first.x509, {}, { "invite-a", "pending-pin-a" });
  nvhttp::add_paired_client_for_test("Second", second.x509, {}, { "invite-b", "pending-pin-b" });
  const auto old_cert = crypto::x509(first.x509);
  const auto old_session = nvhttp::pairing::session_authorization(old_cert.get());
  const auto unaffected_session = nvhttp::pairing::session_authorization("second");
  ASSERT_FALSE(old_session.expired());
  ASSERT_FALSE(unaffected_session.expired());

  auto state = nlohmann::json::parse(std::ifstream(config::nvhttp.file_state));
  auto &devices = state.at("root").at("named_devices");
  const auto replacement = crypto::gen_creds("policy-replacement", 2048);
  devices.at(0)["cert"] = replacement.x509;
  devices.at(1)["cert"] = second.x509 + "\n";
  std::ofstream(config::nvhttp.file_state) << state;
  nvhttp::pairing::load_state();

  EXPECT_TRUE(old_session.expired());
  EXPECT_TRUE(nvhttp::consume_invite_consent("first", "invite-a").empty());
  EXPECT_EQ(nvhttp::consume_invite_consent("second", "invite-b"), "pending-pin-b");
  EXPECT_TRUE(nvhttp::pairing::session_authorization(old_cert.get()).expired());
  EXPECT_FALSE(unaffected_session.expired());
  const auto new_cert = crypto::x509(replacement.x509);
  EXPECT_FALSE(nvhttp::pairing::session_authorization(new_cert.get()).expired());
}

TEST(PairedRoutes, OnlyDiscoveryPairingAndEnrollmentPrecedeRemoteApproval) {
  using server_t = web::Server<web::PairedHTTPS>;
  server_t server;
  int calls = 0;
  const auto handler = [&](auto response, auto) {
    ++calls;
    response->write("handler reached");
  };
  for (const auto *path : { "/serverinfo", "/pair", "/api/v1/usb-forwarding", "/applist", "/cancel" }) {
    server.resource[std::string("^") + path + "$"]["GET"] = handler;
  }
  for (const auto *path : { "/api/v1/easytier-enrollment/challenge", "/api/v1/easytier-enrollment/complete",
                            "/ai/completions", "/pair", "/future-feature" }) {
    server.resource[std::string("^") + path + "$"]["POST"] = handler;
  }
  bool approved = false;
  nvhttp::protect_remote_routes(server, [&](const auto &req) { return approved && req->client_uuid == "phone"; });
  const auto request = [&](const std::string &method, const std::string &path) {
    auto req = std::make_shared<web::Request>();
    req->method = method;
    req->path = path;
    req->client_uuid = "phone";
    std::string reply;
    web::detail::ResponseChannel channel;
    channel.send = [&](std::string bytes, auto, bool, bool) { reply += bytes; };
    server.resource.at("^" + path + "$").at(method)(std::make_shared<server_t::Response>(*req, std::move(channel)), req);
    return reply;
  };
  request("GET", "/serverinfo");
  request("GET", "/pair");
  request("POST", "/api/v1/easytier-enrollment/challenge");
  request("POST", "/api/v1/easytier-enrollment/complete");
  ASSERT_EQ(calls, 4);
  for (const bool granted : { false, true, false }) {
    approved = granted;
    const auto before = calls;
    const auto ai = request("POST", "/ai/completions");
    const auto usb = request("GET", "/api/v1/usb-forwarding");
    EXPECT_EQ(calls, before + (granted ? 2 : 0));
    if (!granted) {
      EXPECT_TRUE(ai.starts_with("HTTP/1.1 403"));
      EXPECT_TRUE(usb.starts_with("HTTP/1.1 403"));
      EXPECT_EQ(usb.find("token"), std::string::npos);
    }
  }
  EXPECT_TRUE(request("GET", "/applist").starts_with("HTTP/1.1 403"));
  EXPECT_TRUE(request("POST", "/pair").starts_with("HTTP/1.1 403"));
  EXPECT_TRUE(request("POST", "/future-feature").starts_with("HTTP/1.1 403"));
  const auto cancel = request("GET", "/cancel");
  EXPECT_NE(cancel.find(R"(status_code="403")"), std::string::npos);
  EXPECT_NE(cancel.find("<cancel>0</cancel>"), std::string::npos);
}

TEST_F(PairingPolicy, PausedTlsPeerGetsForbiddenAndRemovedPeerGetsUnauthorized) {
  using namespace std::chrono_literals;
  namespace asio = boost::asio;
  namespace beast_http = boost::beast::http;
  const auto certificate_path = directory / "tls-cert.pem";
  const auto key_path = directory / "tls-key.pem";
  std::ofstream(certificate_path) << first.x509;
  std::ofstream(key_path) << first.pkey;

  web::Server<web::PairedHTTPS> server(certificate_path.string(), key_path.string());
  server.config.address = "127.0.0.1";
  server.verify = [](SSL *ssl) { return nvhttp::pairing::verify_https_peer(ssl, true); };
  server.identify = nvhttp::pairing::client_uuid_for_cert;
  server.on_verify_failed = nvhttp::pairing::reject_https_peer;
  std::atomic_int allowed_requests {0};
  server.resource["^/probe$"]["GET"] = [&](auto response, auto request) {
    ++allowed_requests;
    response->write(request->client_uuid);
  };
  std::promise<unsigned short> ready;
  auto port = ready.get_future();
  std::thread listener([&]() { server.start([&](unsigned short value) { ready.set_value(value); }); });
  auto cleanup = util::fail_guard([&]() { server.stop(); listener.join(); });
  ASSERT_EQ(port.wait_for(10s), std::future_status::ready);
  const auto bound_port = port.get();

  asio::io_context context;
  asio::ssl::context tls(asio::ssl::context::tls_client);
  tls.set_verify_mode(asio::ssl::verify_none);
  tls.use_certificate_chain_file(certificate_path.string());
  tls.use_private_key_file(key_path.string(), asio::ssl::context::pem);
  const auto connect = [&]() {
    asio::ssl::stream<asio::ip::tcp::socket> socket(context, tls);
    socket.lowest_layer().connect({ asio::ip::make_address("127.0.0.1"), bound_port });
    socket.handshake(asio::ssl::stream_base::client);
    return socket;
  };
  const auto request = [](auto &socket) {
    beast_http::request<beast_http::empty_body> message { beast_http::verb::get, "/probe", 11 };
    message.set(beast_http::field::host, "localhost");
    beast_http::write(socket, message);
  };
  const auto response = [](auto &socket) {
    boost::beast::flat_buffer buffer;
    beast_http::response<beast_http::string_body> message;
    beast_http::read(socket, buffer, message);
    return message;
  };
  const auto verify_rejection = [&](auto &socket, const std::string &xml_status) {
    const auto message = response(socket);
    EXPECT_EQ(message.result(), beast_http::status::ok);
    EXPECT_FALSE(message.keep_alive());
    EXPECT_NE(message.body().find(xml_status), std::string::npos);
  };

  auto established = connect();
  request(established);
  ASSERT_EQ(response(established).body(), "first");
  ASSERT_TRUE(nvhttp::set_client_enabled("first", false));
  request(established);
  verify_rejection(established, R"(status_code="403")");

  auto paused = connect();
  const auto disabled = response(paused);
  EXPECT_EQ(disabled.result(), beast_http::status::ok);
  EXPECT_FALSE(disabled.keep_alive());
  EXPECT_NE(disabled.body().find(R"(status_code="403")"), std::string::npos);
  EXPECT_NE(disabled.body().find(R"(status_message="Client disabled")"), std::string::npos);

  ASSERT_TRUE(nvhttp::set_client_enabled("first", true));
  auto resumed = connect();
  request(resumed);
  ASSERT_EQ(response(resumed).body(), "first");
  ASSERT_EQ(nvhttp::unpair_client("first"), 1);
  request(resumed);
  verify_rejection(resumed, R"(status_code="401")");
  auto removed = connect();
  verify_rejection(removed, R"(status_code="401")");
  EXPECT_EQ(allowed_requests.load(), 2);
}

TEST_F(PairingPolicy, ClientFamilyEvidencePersistsWithoutChangingPairing) {
  client_family::observation_t observation;
  observation.now = 1762243200;
  client_family::add_header(observation, "User-Agent", "MoonlightEnhanced/1.3.9 CFNetwork/1498.1.5 Darwin/23.5.0");

  const auto record = nvhttp::observe_client_family("first", observation);
  EXPECT_EQ(record.family, client_family::family_e::moonlight_macos_enhanced);
  EXPECT_EQ(record.version, "1.3.9");
  EXPECT_EQ(record.os, "macos");
  EXPECT_EQ(record.last_seen, observation.now);

  const auto find_client = [](const nlohmann::json &clients, const std::string &uuid) {
    for (const auto &client : clients) {
      if (client.value("uuid", std::string {}) == uuid) {
        return client;
      }
    }
    return nlohmann::json {};
  };

  const auto listed = find_client(nvhttp::get_all_clients(), "first");
  ASSERT_FALSE(listed.is_null());
  EXPECT_EQ(listed.at("family"), "moonlight-macos-enhanced");
  EXPECT_EQ(listed.at("official"), true);
  EXPECT_EQ(listed.at("version"), "1.3.9");
  EXPECT_EQ(listed.at("os"), "macos");
  EXPECT_EQ(listed.at("last_seen"), observation.now);
  EXPECT_TRUE(listed.at("family_source").get<std::string>().starts_with("moonlight-macos-enhanced-user-agent:"));
  EXPECT_EQ(listed.at("name"), "Same display name");

  {
    std::ifstream file { config::nvhttp.file_state };
    const auto state = nlohmann::json::parse(file);
    const auto persisted = find_client(state.at("root").at("named_devices"), "first");
    ASSERT_FALSE(persisted.is_null());
    EXPECT_EQ(persisted.at("family"), "moonlight-macos-enhanced");
    EXPECT_EQ(persisted.at("family_version"), "1.3.9");
    EXPECT_EQ(persisted.at("family_os"), "macos");
    EXPECT_EQ(persisted.at("family_last_seen"), std::to_string(observation.now));
  }

  nvhttp::pairing::load_state();
  const auto reloaded = find_client(nvhttp::get_all_clients(), "first");
  ASSERT_FALSE(reloaded.is_null());
  EXPECT_EQ(reloaded.at("family"), "moonlight-macos-enhanced");
  EXPECT_EQ(reloaded.at("version"), "1.3.9");
  EXPECT_EQ(reloaded.at("last_seen"), observation.now);
  EXPECT_TRUE(nvhttp::is_client_enabled("first"));
}

TEST_F(PairingPolicy, PairedClientIsFoundByUuidWithItsNameAndFamily) {
  client_family::observation_t observation;
  observation.now = 1762243200;
  client_family::add_header(observation, "User-Agent", "MoonlightEnhanced/1.3.9 CFNetwork/1498.1.5 Darwin/23.5.0");
  nvhttp::observe_client_family("second", observation);

  const auto found = nvhttp::find_paired_client("second");
  ASSERT_TRUE(found.has_value());
  EXPECT_EQ(found->name, "Same display name");
  EXPECT_EQ(found->family.family, client_family::family_e::moonlight_macos_enhanced);
  EXPECT_EQ(found->family.os, "macos");

  // The name a session reports follows the paired entry, including a rename.
  EXPECT_EQ(client_family::session_client_name("unknown", found->name), "Same display name");
  ASSERT_TRUE(nvhttp::rename_client("second", "Living room Mac"));
  EXPECT_EQ(client_family::session_client_name("unknown", nvhttp::find_paired_client("second")->name), "Living room Mac");

  EXPECT_FALSE(nvhttp::find_paired_client("not-paired").has_value());
  EXPECT_FALSE(nvhttp::find_paired_client("").has_value());
}
