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
  ASSERT_TRUE(nvhttp::is_client_enabled("first"));
  ASSERT_EQ(nvhttp::pairing::verify_client_certificate(certificate.get(), false), nullptr);
  ASSERT_TRUE(nvhttp::set_client_enabled("first", false));
  EXPECT_NE(nvhttp::pairing::verify_client_certificate(certificate.get(), false), nullptr);
  EXPECT_NE(nvhttp::pairing::verify_client_certificate(certificate.get(), true), nullptr);
  EXPECT_TRUE(nvhttp::pairing::client_uuid_for_cert(certificate.get()).empty());
  EXPECT_FALSE(nvhttp::pairing::session_revocation_flag_for_cert(certificate.get()));
  EXPECT_EQ(nvhttp::pairing::verify_client_certificate(other.get(), false), nullptr);
  EXPECT_EQ(nvhttp::get_all_clients().size(), 2U);
  nvhttp::pairing::load_state();
  EXPECT_FALSE(nvhttp::is_client_enabled("first"));
  EXPECT_TRUE(nvhttp::is_client_enabled("second"));
  EXPECT_NE(nvhttp::pairing::verify_client_certificate(certificate.get(), true), nullptr);
  ASSERT_TRUE(nvhttp::set_client_enabled("first", true));
  EXPECT_EQ(nvhttp::pairing::verify_client_certificate(certificate.get(), false), nullptr);
  EXPECT_EQ(nvhttp::pairing::client_uuid_for_cert(certificate.get()), "first");
  std::ifstream file(config::nvhttp.file_state);
  EXPECT_EQ(nlohmann::json::parse(file).at("other_state"), "retained");
}

TEST_F(PairingPolicy, FailedPersistenceDoesNotReportSuccessOrChangeTrust) {
  auto certificate = crypto::x509(first.x509);
  config::nvhttp.file_state = directory.string();
  EXPECT_FALSE(nvhttp::set_client_enabled("first", false));
  EXPECT_TRUE(nvhttp::is_client_enabled("first"));
  EXPECT_EQ(nvhttp::pairing::verify_client_certificate(certificate.get(), false), nullptr);
  EXPECT_FALSE(nvhttp::set_client_enabled("unknown", false));
}

TEST_F(PairingPolicy, UnpairKeepsTheOtherClientsSessionFlag) {
  const auto first_session = nvhttp::pairing::session_revocation_flag("first");
  const auto second_session = nvhttp::pairing::session_revocation_flag("second");
  ASSERT_TRUE(first_session);
  ASSERT_TRUE(second_session);

  ASSERT_EQ(nvhttp::unpair_client("first"), 1);
  EXPECT_TRUE(first_session->load());
  EXPECT_FALSE(second_session->load());
  EXPECT_EQ(nvhttp::pairing::session_revocation_flag("second"), second_session);
  EXPECT_EQ(nvhttp::get_all_clients().size(), 1U);
}

TEST_F(PairingPolicy, CorruptStateDuringUnpairRevokesEveryClearedSession) {
  const auto first_session = nvhttp::pairing::session_revocation_flag("first");
  const auto second_session = nvhttp::pairing::session_revocation_flag("second");
  ASSERT_TRUE(first_session);
  ASSERT_TRUE(second_session);

  std::ofstream(config::nvhttp.file_state) << "{";
  ASSERT_EQ(nvhttp::unpair_client("first"), 1);
  EXPECT_TRUE(first_session->load());
  EXPECT_TRUE(second_session->load());
  EXPECT_TRUE(nvhttp::get_all_clients().empty());
  EXPECT_FALSE(nvhttp::pairing::session_revocation_flag("second"));
}

TEST_F(PairingPolicy, MissingStateRevokesSessionsWithoutRecreatingTheFile) {
  const auto session = nvhttp::pairing::session_revocation_flag("first");
  ASSERT_TRUE(session);

  ASSERT_TRUE(std::filesystem::remove(config::nvhttp.file_state));
  nvhttp::pairing::load_state();
  EXPECT_TRUE(session->load());
  EXPECT_TRUE(nvhttp::get_all_clients().empty());
  EXPECT_FALSE(std::filesystem::exists(config::nvhttp.file_state));
}

TEST_F(PairingPolicy, ReloadRevokesRemovedAndDisabledClients) {
  const auto first_session = nvhttp::pairing::session_revocation_flag("first");
  const auto second_session = nvhttp::pairing::session_revocation_flag("second");
  ASSERT_TRUE(first_session);
  ASSERT_TRUE(second_session);

  const auto original = nlohmann::json::parse(std::ifstream(config::nvhttp.file_state));
  auto edited = original;
  auto &devices = edited.at("root").at("named_devices");
  devices.erase(devices.begin());
  devices.at(0)["enabled"] = false;
  std::ofstream(config::nvhttp.file_state) << edited;
  nvhttp::pairing::load_state();
  EXPECT_TRUE(first_session->load());
  EXPECT_TRUE(second_session->load());
  EXPECT_FALSE(nvhttp::pairing::session_revocation_flag("first"));
  EXPECT_FALSE(nvhttp::pairing::session_revocation_flag("second"));

  std::ofstream(config::nvhttp.file_state) << original;
  nvhttp::pairing::load_state();
  const auto new_session = nvhttp::pairing::session_revocation_flag("second");
  ASSERT_TRUE(new_session);
  EXPECT_NE(new_session, second_session);
  EXPECT_FALSE(new_session->load());
  EXPECT_TRUE(second_session->load());
}

TEST_F(PairingPolicy, ReloadRevokesReplacedCertificatesAndKeepsEquivalentOnes) {
  const auto first_cert = crypto::x509(first.x509);
  const auto second_cert = crypto::x509(second.x509);
  const auto first_session = nvhttp::pairing::session_revocation_flag_for_cert(first_cert.get());
  const auto second_session = nvhttp::pairing::session_revocation_flag_for_cert(second_cert.get());
  ASSERT_TRUE(first_session);
  ASSERT_TRUE(second_session);

  auto state = nlohmann::json::parse(std::ifstream(config::nvhttp.file_state));
  auto &devices = state.at("root").at("named_devices");
  const auto replacement = crypto::gen_creds("policy-replacement", 2048);
  devices.at(0)["cert"] = replacement.x509;
  devices.at(1)["cert"] = second.x509 + "\n";
  std::ofstream(config::nvhttp.file_state) << state;
  nvhttp::pairing::load_state();
  EXPECT_TRUE(first_session->load());
  EXPECT_FALSE(second_session->load());
  EXPECT_FALSE(nvhttp::pairing::session_revocation_flag_for_cert(first_cert.get()));
  const auto replacement_cert = crypto::x509(replacement.x509);
  const auto replacement_session = nvhttp::pairing::session_revocation_flag_for_cert(replacement_cert.get());
  ASSERT_TRUE(replacement_session);
  EXPECT_NE(replacement_session, first_session);
  EXPECT_FALSE(replacement_session->load());
  EXPECT_EQ(nvhttp::pairing::session_revocation_flag("first"), replacement_session);
  EXPECT_EQ(nvhttp::pairing::session_revocation_flag_for_cert(second_cert.get()), second_session);
}

TEST_F(PairingPolicy, DisablingRevokesAnAlreadyEstablishedTlsConnection) {
  using namespace std::chrono_literals;
  namespace asio = boost::asio;
  namespace beast_http = boost::beast::http;
  const auto certificate_path = directory / "tls-cert.pem";
  const auto key_path = directory / "tls-key.pem";
  std::ofstream(certificate_path) << first.x509;
  std::ofstream(key_path) << first.pkey;
  web::Server<web::PairedHTTPS> server(certificate_path.string(), key_path.string());
  server.config.address = "127.0.0.1";
  server.config.port = 0;
  server.verify = [](SSL *ssl) {
    crypto::x509_t certificate {
#if OPENSSL_VERSION_MAJOR >= 3
      SSL_get1_peer_certificate(ssl)
#else
      SSL_get_peer_certificate(ssl)
#endif
    };
    return certificate && !nvhttp::pairing::verify_client_certificate(certificate.get(), true);
  };
  server.identify = [](X509 *certificate) { return nvhttp::pairing::client_uuid_for_cert(certificate); };
  server.resource["^/probe$"]["GET"] = [](auto response, auto) { response->write("allowed"); };
  server.on_verify_failed = [](auto response, auto) { response->write(web::StatusCode::unauthorized, "denied"); };
  std::promise<unsigned short> ready;
  auto port = ready.get_future();
  std::thread listener([&]() { server.start([&](unsigned short value) { ready.set_value(value); }); });
  auto cleanup = util::fail_guard([&]() { server.stop(); listener.join(); });
  ASSERT_EQ(port.wait_for(10s), std::future_status::ready);
  asio::io_context context;
  asio::ssl::context tls(asio::ssl::context::tls_client);
  tls.set_verify_mode(asio::ssl::verify_none);
  tls.use_certificate_chain_file(certificate_path.string());
  tls.use_private_key_file(key_path.string(), asio::ssl::context::pem);
  asio::ssl::stream<asio::ip::tcp::socket> socket(context, tls);
  socket.lowest_layer().connect({ asio::ip::make_address("127.0.0.1"), port.get() });
  socket.handshake(asio::ssl::stream_base::client);
  boost::beast::flat_buffer buffer;
  const auto request = [&]() {
    beast_http::request<beast_http::empty_body> message { beast_http::verb::get, "/probe", 11 };
    message.set(beast_http::field::host, "localhost");
    beast_http::write(socket, message);
    beast_http::response<beast_http::string_body> response;
    beast_http::read(socket, buffer, response);
    return response.result_int();
  };
  ASSERT_EQ(request(), 200U);
  ASSERT_TRUE(nvhttp::set_client_enabled("first", false));
  EXPECT_EQ(request(), 401U);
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
