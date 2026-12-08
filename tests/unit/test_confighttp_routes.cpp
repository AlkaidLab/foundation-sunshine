/**
 * @file tests/unit/test_confighttp_routes.cpp
 * @brief Route inventory and HTTPS authorization regression tests.
 */
#include "src/http/client.h"
#include <array>
#include <atomic>
#include <boost/asio/ssl.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <set>
#include <thread>
#include <vector>

#include "src/config.h"
#include "src/confighttp/auth.h"
#include "src/confighttp/local_auth_token.h"
#include "src/confighttp/routes.h"
#include "src/crypto.h"
#include "src/display_device/vdd_settings.h"
#include "src/file_handler.h"
#include "src/file_mapping/file_mapping_store.h"
#include "src/httpcommon.h"
#include "src/platform/common.h"
#include "src/utility.h"

namespace {
  class ConfigHttpRoutes: public testing::Test {
  protected:
    std::filesystem::path directory;
    std::unique_ptr<confighttp::https_server_t> server;
    std::thread listener;
    unsigned short bound_port = 0;
    std::string previous_username;
    std::string previous_password;
    std::string previous_salt;

    void
    SetUp() override {
      previous_username = config::sunshine.username;
      previous_password = config::sunshine.password;
      previous_salt = config::sunshine.salt;
      config::sunshine.username = "route-regression-test";
      config::sunshine.salt = "route-regression-salt";
      config::sunshine.password = util::hex(crypto::hash("wire-password" + config::sunshine.salt)).to_string();
      directory = std::filesystem::temp_directory_path() /
                  ("sunshine-confighttp-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
      std::filesystem::create_directories(directory);
      const auto credentials = crypto::gen_creds("localhost", 2048);
      std::ofstream(directory / "cert.pem") << credentials.x509;
      std::ofstream(directory / "key.pem") << credentials.pkey;
      server = std::make_unique<confighttp::https_server_t>((directory / "cert.pem").string(), (directory / "key.pem").string());
      confighttp::register_routes(*server);
    }

    void
    TearDown() override {
      if (server) {
        server->stop();
      }
      if (listener.joinable()) {
        listener.join();
      }
      server.reset();
      config::sunshine.username = previous_username;
      config::sunshine.password = previous_password;
      config::sunshine.salt = previous_salt;
      std::error_code ignored;
      std::filesystem::remove_all(directory, ignored);
    }

    std::unique_ptr<web::Client<web::HTTPS>>
    connect() {
      server->config.address = "127.0.0.1";
      server->config.port = 0;
      server->config.timeout_content = 5;
      auto ready = std::make_shared<std::promise<unsigned short>>();
      auto startup_signaled = std::make_shared<std::atomic_bool>(false);
      auto port = ready->get_future();
      listener = std::thread([this, ready, startup_signaled] {
        try {
          server->start([ready, startup_signaled](unsigned short bound_port) {
            startup_signaled->store(true);
            ready->set_value(bound_port);
          });
        }
        catch (...) {
          if (!startup_signaled->exchange(true)) {
            ready->set_exception(std::current_exception());
          }
        }
      });
      if (port.wait_for(std::chrono::seconds(10)) != std::future_status::ready) {
        throw std::runtime_error("test HTTPS listener did not start");
      }
      bound_port = port.get();
      auto client = std::make_unique<web::Client<web::HTTPS>>("127.0.0.1:" + std::to_string(bound_port), false);
      client->config.timeout = 5;
      client->config.timeout_connect = 5;
      return client;
    }

    static std::string
    authorization() {
      return "Basic cm91dGUtcmVncmVzc2lvbi10ZXN0OndpcmUtcGFzc3dvcmQ=";
    }

    std::string
    raw_get(const std::string &path) {
      boost::asio::io_context io;
      boost::asio::ssl::context tls(boost::asio::ssl::context::tls_client);
      boost::asio::ssl::stream<boost::asio::ip::tcp::socket> socket(io, tls);
      socket.set_verify_mode(boost::asio::ssl::verify_none);
      socket.lowest_layer().connect({ boost::asio::ip::make_address("127.0.0.1"), bound_port });
      socket.handshake(boost::asio::ssl::stream_base::client);
      const std::string request = "GET " + path + " HTTP/1.1\r\nHost: localhost\r\n\r\n";
      boost::asio::write(socket, boost::asio::buffer(request));
      std::string response;
      std::array<char, 1024> buffer {};
      boost::system::error_code error;
      do {
        const auto size = socket.read_some(boost::asio::buffer(buffer), error);
        response.append(buffer.data(), size);
      } while (!error);
      return response;
    }
  };

  using route_inventory_t = std::set<std::pair<std::string, std::string>>;

  route_inventory_t
  inventory(const confighttp::https_server_t &server) {
    route_inventory_t result;
    for (const auto &[pattern, methods] : server.resource) {
      for (const auto &[method, handler] : methods) {
        EXPECT_TRUE(handler) << pattern.str << ' ' << method;
        result.emplace(pattern.str, method);
      }
    }
    return result;
  }
}  // namespace

TEST_F(ConfigHttpRoutes, PreservesThePreSplitRouteInventory) {
  std::ifstream file(std::filesystem::path(SUNSHINE_SOURCE_DIR) / "tests/fixtures/confighttp_routes.json");
  ASSERT_TRUE(file.is_open());
  const auto fixture = nlohmann::json::parse(file);
  route_inventory_t expected;
  for (const auto &entry : fixture) {
#ifndef _WIN32
    if (entry.value("windows", false)) {
      continue;
    }
#endif
    expected.emplace(entry.at("pattern").get<std::string>(), entry.at("method").get<std::string>());
  }
  EXPECT_EQ(inventory(*server), expected);
  ASSERT_EQ(server->default_resource.size(), 1);
  EXPECT_TRUE(server->default_resource.at("GET"));
}

TEST_F(ConfigHttpRoutes, RouteCompositionIsIdempotentAndCanBeCopiedToLoopback) {
  const auto first = inventory(*server);
  confighttp::register_routes(*server);
  EXPECT_EQ(inventory(*server), first);
  confighttp::https_server_t loopback((directory / "cert.pem").string(), (directory / "key.pem").string());
  loopback.resource = server->resource;
  loopback.default_resource = server->default_resource;
  EXPECT_EQ(inventory(loopback), first);
  EXPECT_EQ(loopback.default_resource.size(), server->default_resource.size());
}

TEST_F(ConfigHttpRoutes, LocaleRemainsPublicAndKeepsLegacyResponseShape) {
  config::sunshine.username.clear();
  auto client = connect();
  const auto response = client->request("GET", "/api/configLocale");
  EXPECT_EQ(response->status_code, "200 OK");
  const auto body = nlohmann::json::parse(response->content.string());
  EXPECT_EQ(body["status"], "true");
  EXPECT_EQ(body["locale"], config::sunshine.locale);
}

TEST_F(ConfigHttpRoutes, OrdinaryWebUiCredentialsCannotManageFileMappings) {
  auto client = connect();
  for (const std::string method : { "GET", "POST", "PATCH", "DELETE" }) {
    std::string path = "/api/v1/file-mapping/mappings";
    if (method == "PATCH" || method == "DELETE") path += "/test";
    EXPECT_EQ(client->request(method, path, "{}", { { "Authorization", authorization() }, { "Content-Type", "application/json" } })->status_code, "403 Forbidden") << method;
  }
}

TEST_F(ConfigHttpRoutes, RuntimeSessionsStillRequiresAuthentication) {
  auto client = connect();
  const auto response = client->request("GET", "/api/runtime/sessions");
  EXPECT_EQ(response->status_code, "401 Unauthorized");
  const auto body = nlohmann::json::parse(response->content.string());
  EXPECT_EQ(body["code"], "unauthenticated");
}

TEST_F(ConfigHttpRoutes, RuntimeSessionsReportsLocalDiagnosticsAccess) {
  const auto old_origin = http::origin_web_ui_allowed;
  auto restore = util::fail_guard([&] { http::origin_web_ui_allowed = old_origin; });
  http::origin_web_ui_allowed = net::WAN;
  auto client = connect();
  web::CaseInsensitiveMultimap headers { { "Authorization", authorization() } };

  const auto local = client->request("GET", "/api/runtime/sessions", "", headers);
  ASSERT_EQ(local->status_code, "200 OK");
  ASSERT_NE(local->header.find("Cache-Control"), local->header.end());
  EXPECT_EQ(local->header.find("Cache-Control")->second, "no-store");
  EXPECT_EQ(nlohmann::json::parse(local->content.string())["local_runtime_allowed"], true);

  headers.emplace("X-Forwarded-For", "127.0.0.1");
  const auto forwarded = client->request("GET", "/api/runtime/sessions", "", headers);
  ASSERT_EQ(forwarded->status_code, "200 OK");
  EXPECT_EQ(nlohmann::json::parse(forwarded->content.string())["local_runtime_allowed"], false);
  for (const auto *path : { "/api/perf/current", "/api/runtime/system", "/api/runtime/hdr", "/api/runtime/hdr-calibration" }) {
    EXPECT_EQ(client->request("GET", path, "", headers)->status_code, "403 Forbidden") << path;
  }
  headers.emplace("Content-Type", "application/json");
  EXPECT_EQ(client->request("POST", "/api/perf/frame-rates", "{}", headers)->status_code, "403 Forbidden");
}

TEST_F(ConfigHttpRoutes, NativePanelCanShareListRenameAndRevokeALocalFolder) {
  const auto previous_path = config::sunshine.config_file;
  const auto previous_config = config::nvhttp.file_mappings;
  const auto previous_shares = file_mapping_store::global().snapshot();
  auto restore = util::fail_guard([&] {
    config::sunshine.config_file = previous_path;
    config::nvhttp.file_mappings = previous_config;
    file_mapping_store::global().replace(previous_shares);
  });
  config::sunshine.config_file = (directory / "sunshine.conf").string();
  file_mapping_store::global().replace({});
  ASSERT_TRUE(confighttp::local_auth_token::initialize());
  std::string credential;
  std::ifstream(directory / "local-auth.token") >> credential;
  ASSERT_EQ(credential.size(), 64u);
  const web::CaseInsensitiveMultimap headers { { "Content-Type", "application/json" }, { "X-Sunshine-Local-Token", credential } };
  const std::string path = "/api/v1/file-mapping/mappings";
  auto client = connect();
  const auto folder = directory / "shared";
  ASSERT_TRUE(std::filesystem::create_directory(folder));
  const auto create = client->request("POST", path, nlohmann::json { { "path", folder.generic_string() } }.dump(), headers);
  ASSERT_EQ(create->status_code, "200 OK");
  const auto id = nlohmann::json::parse(create->content.string()).at("mapping").at("id").get<std::string>();
  const auto entry = path + "/" + id;
  ASSERT_EQ(client->request("PATCH", entry, R"({"name":"renamed"})", headers)->status_code, "200 OK");
  auto frame_headers = headers;
  frame_headers.emplace("Sec-Fetch-Site", "same-origin");
  frame_headers.emplace("Referer", "http://127.0.0.1:48081/");
  const auto list = client->request("GET", path, "", frame_headers);
  ASSERT_EQ(list->status_code, "200 OK");
  const auto listed = nlohmann::json::parse(list->content.string());
  ASSERT_EQ(listed.at("mappings").size(), 1u);
  EXPECT_EQ(listed.at("mappings").at(0).at("name"), "renamed");
  EXPECT_EQ(client->request("DELETE", entry, "", headers)->status_code, "200 OK");
  EXPECT_TRUE(file_mapping_store::global().snapshot().empty());
}

TEST_F(ConfigHttpRoutes, RejectsCrossSiteBrowserApiRequests) {
  auto client = connect();
  const auto response = client->request("GET", "/api/v1/file-mapping/mappings", "", { { "Origin", "https://evil.example" } });
  EXPECT_EQ(response->status_code, "403 Forbidden");
  EXPECT_EQ(nlohmann::json::parse(response->content.string())["error"], "Cross-site request denied");
}

TEST_F(ConfigHttpRoutes, RejectsDuplicateOriginHeaders) {
  auto client = connect();
  const auto response = client->request("GET", "/api/v1/file-mapping/mappings", "", { { "Origin", "https://evil.example" }, { "Origin", "https://localhost" } });
  EXPECT_EQ(response->status_code, "403 Forbidden");
}

TEST_F(ConfigHttpRoutes, RequiresJsonBeforeCallingMutationHandlers) {
  auto client = connect();
  const auto response = client->request("POST", "/api/ai/config", "{}");
  EXPECT_EQ(response->status_code, "400 Bad Request");
  EXPECT_EQ(nlohmann::json::parse(response->content.string())["error"], "Content type not provided");
  const auto wrong_type = client->request("POST", "/api/apps", "{}", { { "Content-Type", "text/plain" } });
  EXPECT_EQ(wrong_type->status_code, "400 Bad Request");
  EXPECT_EQ(nlohmann::json::parse(wrong_type->content.string())["error"], "Content type mismatch");
}

TEST_F(ConfigHttpRoutes, FirstRunPasswordStillRejectsCrossSiteSources) {
  config::sunshine.username.clear();
  auto client = connect();
  const auto response = client->request("POST", "/api/password", "{}", { { "Content-Type", "application/json" }, { "Origin", "https://evil.example" } });
  EXPECT_EQ(response->status_code, "403 Forbidden");
  const auto unauthenticated = client->request("GET", "/api/runtime/sessions");
  EXPECT_EQ(unauthenticated->status_code, "401 Unauthorized");
  const auto body = nlohmann::json::parse(unauthenticated->content.string());
  EXPECT_EQ(body["code"], "unauthenticated");
  EXPECT_EQ(body["setup_required"], true);
  EXPECT_EQ(unauthenticated->header.count("Location"), 0);
}

TEST_F(ConfigHttpRoutes, AiPreflightRemainsAccessibleWithoutCredentials) {
  config::sunshine.username.clear();
  auto client = connect();
  const auto response = client->request("OPTIONS", "/api/ai/chat/completions");
  EXPECT_EQ(response->status_code, "204 No Content");
  ASSERT_NE(response->header.find("Access-Control-Allow-Methods"), response->header.end());
  EXPECT_EQ(response->header.find("Access-Control-Allow-Methods")->second, "GET, POST, OPTIONS");
}

TEST_F(ConfigHttpRoutes, AiStreamStillRejectsCrossSiteAndDuplicateOriginBeforeStartingSse) {
  auto client = connect();
  for (const auto &headers : {
         web::CaseInsensitiveMultimap { { "Content-Type", "application/json" }, { "Origin", "https://evil.example" } },
         web::CaseInsensitiveMultimap { { "Content-Type", "application/json" }, { "Origin", "https://localhost" }, { "Origin", "https://evil.example" } } }) {
    const auto response = client->request("POST", "/api/ai/chat/completions", R"({"stream":true})", headers);
    EXPECT_EQ(response->status_code, "403 Forbidden");
    EXPECT_EQ(nlohmann::json::parse(response->content.string())["error"], "Cross-site request denied");
    EXPECT_EQ(response->header.count("Transfer-Encoding"), 0);
  }
}

TEST_F(ConfigHttpRoutes, AiStreamStillRequiresInitialCredentialsAndJson) {
  config::sunshine.username.clear();
  auto client = connect();
  const auto response = client->request("POST", "/api/ai/chat/completions", R"({"stream":true})", { { "Content-Type", "application/json" } });
  EXPECT_EQ(response->status_code, "401 Unauthorized");
  EXPECT_EQ(nlohmann::json::parse(response->content.string())["code"], "unauthenticated");
  EXPECT_EQ(response->header.count("Transfer-Encoding"), 0);
  EXPECT_EQ(client->request("POST", "/api/ai/chat/completions", R"({"stream":true})")->status_code, "400 Bad Request");
}

TEST_F(ConfigHttpRoutes, LocalLogoutAndUnknownRouteKeepTheirStatusCodes) {
  auto client = connect();
  EXPECT_EQ(client->request("POST", "/api/logout")->status_code, "200 OK");
  // Preserve the nonstandard status while using a complete Beast message.
  const auto wire = raw_get("/does-not-exist");
  EXPECT_TRUE(wire.starts_with("HTTP/1.1 444 No Response\r\n"));
  boost::beast::http::response_parser<boost::beast::http::string_body> parser;
  parser.eager(true);
  boost::system::error_code ec;
  parser.put(boost::asio::buffer(wire), ec);
  ASSERT_FALSE(ec) << ec.message();
  EXPECT_TRUE(parser.is_done());
  EXPECT_EQ(parser.get().result_int(), 444);
  EXPECT_FALSE(parser.get().keep_alive());
}

TEST_F(ConfigHttpRoutes, EveryRegisteredRouteDispatchesItsMethodPathAndCapturesOverTls) {
  auto replace = [](std::string &value, const std::string &from, const std::string &to) {
    size_t pos = 0;
    while ((pos = value.find(from, pos)) != std::string::npos) {
      value.replace(pos, from.size(), to);
      pos += to.size();
    }
  };
  struct Case {
    std::string path, method, marker, capture;
  };
  std::vector<Case> cases;
  for (auto &[pattern, methods] : server->resource) {
    auto path = pattern.str.substr(1, pattern.str.size() - 2);
    // The poster route has nested alternatives and only accepts packaged names.
    if (path.starts_with("/(privacy-screen/")) path = "/privacy-screen/do-not-disturb/door-hanger.jpg";
    replace(path, "([0-9]+)", "42");
    // Captures with a narrower alphabet need a sample the pattern accepts.
    replace(path, "([0-9a-f]+)", "ab12");
    replace(path, "(icon|card|banner|hero)", "icon");
    // A file a client copied: session id, offer id, entry index.
    replace(path, "([0-9]{1,20})", "42");
    replace(path, "([0-9a-f]{64})", std::string(64, 'a'));
    replace(path, "([0-9]{1,6})", "3");
    // The remaining captures are component and clipboard/file-mapping IDs.
    path = std::regex_replace(path, std::regex(R"(\([^)]*\))"), "id_1");
    replace(path, "\\/", "/");
    replace(path, "/?", "/");
    replace(path, ".+", "file.bin");
    std::smatch match;
    ASSERT_TRUE(std::regex_match(path, match, pattern.regex)) << pattern.str << " => " << path;
    for (auto &[method, handler] : methods) {
      const auto marker = pattern.str + ' ' + method;
      cases.push_back({ path, method, marker, match.size() > 1 ? match[1].str() : "" });
      // Verify transport dispatch without executing restart, device, upload or
      // other business mutations during a route compatibility inventory test.
      handler = [marker](auto response, auto request) {
        response->write(nlohmann::json { { "marker", marker }, { "query", request->query_string },
          { "capture", request->path_match.size() > 1 ? request->path_match[1].str() : "" } }
            .dump());
      };
    }
  }
  auto client = connect();
  for (const auto &entry : cases) {
    SCOPED_TRACE(entry.marker);
    const auto response = client->request(entry.method, entry.path + "?transport=beast");
    ASSERT_EQ(response->status_code, "200 OK");
    const auto body = nlohmann::json::parse(response->content.string());
    EXPECT_EQ(body["marker"], entry.marker);
    EXPECT_EQ(body["query"], "transport=beast");
    EXPECT_EQ(body["capture"], entry.capture);
  }
}

#ifdef _WIN32
namespace {
  class ConfigHttpEdid: public ConfigHttpRoutes {
  protected:
    std::filesystem::path vdd_path;
    const std::string original_config = "vdd_edid_native_resolution = 3840x2160\nresolutions = [1920x1080,3840x2160]\nfps = [60,120]\n";
    const std::string original_xml = "<vdd_settings><edid><CustomEdid>true</CustomEdid></edid></vdd_settings>";

    /** @brief Route both configuration writers to a unique fixture directory before accepting HTTPS requests. */
    void
    SetUp() override {
      ConfigHttpRoutes::SetUp();
      previous_config_ = config::sunshine.config_file;
      previous_resolutions_ = config::nvhttp.resolutions;
      previous_fps_ = config::nvhttp.fps;
      previous_max_bitrate_ = config::host_max_bitrate_kbps();
      config::nvhttp.resolutions = { "1920x1080", "2736x1824", "3840x2160" };
      config::nvhttp.fps = { "60", "120" };
      prepared_ = true;
      vdd_path = directory / "vdd_settings.xml";
      display_device::vdd_settings::test_support::set_settings_path(vdd_path);
      const auto config_path = directory / "sunshine.conf";
      config::sunshine.config_file = file_handler::path_to_utf8(config_path);
      std::ofstream(config_path, std::ios::binary) << original_config;
      std::ofstream(vdd_path, std::ios::binary | std::ios::trunc) << original_xml;
    }

    /** @brief Stop requests before restoring fixture paths and advertised runtime lists. */
    void
    TearDown() override {
      ConfigHttpRoutes::TearDown();
      if (!prepared_) return;
      display_device::vdd_settings::test_support::set_settings_path(std::nullopt);
      config::sunshine.config_file = previous_config_;
      config::nvhttp.resolutions = std::move(previous_resolutions_);
      config::nvhttp.fps = std::move(previous_fps_);
      config::set_host_max_bitrate_kbps(previous_max_bitrate_);
    }

  private:
    std::string previous_config_;
    std::vector<std::string> previous_resolutions_, previous_fps_;
    int previous_max_bitrate_ = 0;
    bool prepared_ = false;
  };
}  // namespace

/** @brief Reject an incompatible legacy mode-list request before either file is changed. */
TEST_F(ConfigHttpEdid, LegacyModeRemovalRejectsBeforeWritingEitherConfigFile) {
  auto client = connect();
  for (const auto &payload : {
         nlohmann::json { { "resolutions", "[1920x1080]" }, { "fps", "[60,120]" } },
         nlohmann::json { { "resolutions", "[1920x1080,3840x2160]" }, { "fps", "[120,144]" } } }) {
    const auto response = client->request("POST", "/api/config", payload.dump(), { { "Content-Type", "application/json" }, { "Authorization", authorization() } });
    ASSERT_EQ(response->status_code, "200 OK");
    const auto body = nlohmann::json::parse(response->content.string());
    EXPECT_EQ(body.at("status"), "false");
    EXPECT_NE(body.at("error").get<std::string>().find("EDID native resolution"), std::string::npos);
    EXPECT_EQ(file_handler::read_file(config::sunshine.config_file.c_str()), original_config);
    EXPECT_EQ(file_handler::read_file(file_handler::path_to_utf8(vdd_path).c_str()), original_xml);
  }
}

/** @brief A Default preference saves without requiring or creating driver XML. */
TEST_F(ConfigHttpEdid, DefaultWithoutVddXmlSavesSunshineWithoutCreatingXml) {
  ASSERT_TRUE(std::filesystem::remove(vdd_path));
  auto client = connect();
  const auto payload = nlohmann::json { { "vdd_edid_native_resolution", "default" }, { "sunshine_name", "without-vdd" } };
  const auto response = client->request("POST", "/api/config", payload.dump(), { { "Content-Type", "application/json" }, { "Authorization", authorization() } });
  ASSERT_EQ(response->status_code, "200 OK");
  EXPECT_EQ(nlohmann::json::parse(response->content.string()).at("status"), "true");
  const auto saved = config::get_config_snapshot();
  ASSERT_TRUE(saved);
  EXPECT_EQ(saved->at("vdd_edid_native_resolution"), "default");
  EXPECT_EQ(saved->at("sunshine_name"), "without-vdd");
  EXPECT_FALSE(std::filesystem::exists(vdd_path));
}

/** @brief An explicit EDID choice persists in the host without requiring driver XML. */
TEST_F(ConfigHttpEdid, ExplicitSizeWithoutVddXmlSavesOnlySunshine) {
  ASSERT_TRUE(std::filesystem::remove(vdd_path));
  auto client = connect();
  const auto payload = nlohmann::json { { "vdd_edid_native_resolution", "3840x2160" },
    { "resolutions", "[1920x1080,3840x2160]" }, { "fps", "[60,120]" } };
  const auto response = client->request("POST", "/api/config", payload.dump(), { { "Content-Type", "application/json" }, { "Authorization", authorization() } });
  ASSERT_EQ(response->status_code, "200 OK");
  EXPECT_EQ(nlohmann::json::parse(response->content.string()).at("status"), "true");
  const auto saved = config::get_config_snapshot();
  ASSERT_TRUE(saved);
  EXPECT_EQ(saved->at("vdd_edid_native_resolution"), "3840x2160");
  EXPECT_FALSE(std::filesystem::exists(vdd_path));
}

/** @brief Selection/reset never writes an EDID preference into XML or removes custom EDID policy. */
TEST_F(ConfigHttpEdid, SelectionAndResetStayInSunshineAndPreserveCustomEdid) {
  auto client = connect();
  for (const std::string selection : { "1920x1080", "default" }) {
    const auto payload = nlohmann::json { { "vdd_edid_native_resolution", selection },
      { "resolutions", "[1920x1080,3840x2160]" }, { "fps", "[60,120]" } };
    const auto response = client->request("POST", "/api/config", payload.dump(), { { "Content-Type", "application/json" }, { "Authorization", authorization() } });
    ASSERT_EQ(response->status_code, "200 OK");
    EXPECT_EQ(nlohmann::json::parse(response->content.string()).at("status"), "true");
    const auto saved = config::get_config_snapshot();
    ASSERT_TRUE(saved);
    EXPECT_EQ(saved->at("vdd_edid_native_resolution"), selection);
    const auto xml = file_handler::read_file(file_handler::path_to_utf8(vdd_path).c_str());
    EXPECT_EQ(xml.find("EdidNativeResolution"), std::string::npos);
    EXPECT_NE(xml.find("<CustomEdid>true</CustomEdid>"), std::string::npos);
  }
}

/** @brief An omitted-equivalent list cannot hide an incompatible change to the other list. */
TEST_F(ConfigHttpEdid, EmptyAndNullListsStillValidateOtherModeChanges) {
  auto client = connect();
  for (const auto &blank : { nlohmann::json(""), nlohmann::json("null"), nlohmann::json(nullptr) }) {
    for (const auto &payload : {
           nlohmann::json { { "resolutions", blank }, { "fps", "[120]" } },
           nlohmann::json { { "resolutions", "[1920x1080]" }, { "fps", blank } } }) {
      SCOPED_TRACE(payload.dump());
      const auto before = config::get_config_snapshot();
      const auto response = client->request("POST", "/api/config", payload.dump(), { { "Content-Type", "application/json" }, { "Authorization", authorization() } });
      EXPECT_EQ(nlohmann::json::parse(response->content.string()).at("status"), "false");
      EXPECT_EQ(config::get_config_snapshot(), before);
      EXPECT_EQ(file_handler::read_file(file_handler::path_to_utf8(vdd_path).c_str()), original_xml);
    }
  }
}

/** @brief Resolve blank/null lists for EDID validation without changing legacy full-configuration persistence. */
TEST_F(ConfigHttpEdid, EffectiveModeValidationDoesNotPreserveBlankOrNullLists) {
  auto client = connect();
  for (const auto &blank : { nlohmann::json(""), nlohmann::json("null"), nlohmann::json(nullptr) }) {
    std::ofstream(file_handler::path_from_utf8(config::sunshine.config_file), std::ios::binary | std::ios::trunc) << original_config;
    const auto payload = nlohmann::json { { "vdd_edid_native_resolution", "3840x2160" },
      { "resolutions", blank }, { "fps", blank } };
    SCOPED_TRACE(payload.dump());
    const auto response = client->request("POST", "/api/config", payload.dump(), { { "Content-Type", "application/json" }, { "Authorization", authorization() } });
    ASSERT_EQ(nlohmann::json::parse(response->content.string()).at("status"), "true");
    const auto saved = config::get_config_snapshot();
    ASSERT_TRUE(saved);
    EXPECT_EQ(saved->at("vdd_edid_native_resolution"), "3840x2160");
    EXPECT_EQ(saved->count("resolutions"), 0u);
    EXPECT_EQ(saved->count("fps"), 0u);
    EXPECT_EQ(file_handler::read_file(file_handler::path_to_utf8(vdd_path).c_str()), original_xml);
  }
}

/** @brief A missing list falls back to startup defaults, even if a custom mode exists on disk and in memory. */
TEST_F(ConfigHttpEdid, MissingListsRejectCustomSelectionBeforeEitherWrite) {
  std::ofstream(file_handler::path_from_utf8(config::sunshine.config_file), std::ios::binary | std::ios::trunc)
    << "vdd_edid_native_resolution = 2736x1824\nresolutions = [2736x1824]\nfps = [60]\n";
  const auto before = config::get_config_snapshot();
  ASSERT_TRUE(before);
  auto client = connect();
  const auto post = [&](const nlohmann::json &payload) {
    const auto response = client->request("POST", "/api/config", payload.dump(), { { "Content-Type", "application/json" }, { "Authorization", authorization() } });
    EXPECT_EQ(response->status_code, "200 OK");
    return nlohmann::json::parse(response->content.string());
  };
  for (const auto &payload : {
         nlohmann::json { { "sunshine_name", "legacy-client" } },
         nlohmann::json { { "vdd_edid_native_resolution", "2736x1824" } },
         nlohmann::json { { "resolutions", nullptr }, { "fps", "" } },
         nlohmann::json { { "resolutions", "null" }, { "vdd_edid_native_resolution", "2736x1824" } } }) {
    SCOPED_TRACE(payload.dump());
    const auto body = post(payload);
    EXPECT_EQ(body.at("status"), "false");
    EXPECT_NE(body.at("error").get<std::string>().find("EDID native resolution"), std::string::npos);
    EXPECT_EQ(config::get_config_snapshot(), before);
    EXPECT_EQ(file_handler::read_file(file_handler::path_to_utf8(vdd_path).c_str()), original_xml);
  }
  EXPECT_EQ(post({ { "resolutions", "[2736x1824]" }, { "fps", "[60]" }, { "sunshine_name", "legacy-client" } }).at("status"), "true");
  const auto saved = config::get_config_snapshot();
  ASSERT_TRUE(saved);
  EXPECT_EQ(saved->at("vdd_edid_native_resolution"), "2736x1824");
  EXPECT_EQ(saved->at("resolutions"), "[2736x1824]");
  EXPECT_EQ(saved->at("fps"), "[60]");
}

#endif

TEST_F(ConfigHttpRoutes, BasicCredentialsStillAuthenticateRemoteRequestsAndRejectMalformedBase64) {
  const auto old_salt = config::sunshine.salt;
  const auto old_password = config::sunshine.password;
  const auto old_origin = http::origin_web_ui_allowed;
  auto restore = util::fail_guard([&] {
    config::sunshine.salt = old_salt;
    config::sunshine.password = old_password;
    http::origin_web_ui_allowed = old_origin;
  });
  config::sunshine.salt = "beast-test-salt";
  config::sunshine.password = util::hex(crypto::hash("wire-password" + config::sunshine.salt)).to_string();
  http::origin_web_ui_allowed = net::WAN;
  server->resource["^/api/test-remote-auth$"]["GET"] = [](auto response, auto request) {
    // Simulate the remote address for business authentication while headers
    // and response framing still traverse a real TLS connection.
    request->remote.address(boost::asio::ip::make_address("192.0.2.1"));
    if (confighttp::authenticate(response, request)) response->write("authenticated");
  };
  auto client = connect();
  const std::string good = "Basic cm91dGUtcmVncmVzc2lvbi10ZXN0OndpcmUtcGFzc3dvcmQ=";
  EXPECT_EQ(client->request("GET", "/api/test-remote-auth", "", { { "Authorization", good } })->content.string(), "authenticated");
  for (const auto &bad : { "Basic !!!=", "Basic d3Jvbmc=", "Basic cm91dGUtcmVncmVzc2lvbi10ZXN0Ondyb25n", "Bearer token" }) {
    const auto response = client->request("GET", "/api/test-remote-auth", "", { { "Authorization", bad } });
    EXPECT_EQ(response->status_code, "401 Unauthorized");
    EXPECT_EQ(response->header.count("WWW-Authenticate"), 0);
    EXPECT_EQ(nlohmann::json::parse(response->content.string())["code"], "unauthenticated");
  }
}

TEST_F(ConfigHttpRoutes, ChunkedCoverUploadPreservesDecodedBinaryAndRejectsCrossSiteBeforeWriting) {
  const auto key = directory.filename().string();
  const auto path = platf::appdata() / "covers" / (key + ".png");
  ASSERT_FALSE(std::filesystem::exists(path));
  auto cleanup = util::fail_guard([&] { std::error_code ec; std::filesystem::remove(path, ec); });
  auto client = connect();
  const auto body = nlohmann::json { { "key", key }, { "data", "AAEC/3RhaWw=" } }.dump();
  const auto denied = client->request("POST", "/api/covers/upload", body,
    { { "Content-Type", "application/json" }, { "Origin", "https://evil.example" } });
  EXPECT_EQ(denied->status_code, "403 Forbidden");
  EXPECT_FALSE(std::filesystem::exists(path));
  boost::asio::io_context io;
  boost::asio::ssl::context tls(boost::asio::ssl::context::tls_client);
  boost::asio::ssl::stream<boost::asio::ip::tcp::socket> socket(io, tls);
  socket.set_verify_mode(boost::asio::ssl::verify_none);
  socket.lowest_layer().connect({ boost::asio::ip::make_address("127.0.0.1"), bound_port });
  socket.handshake(boost::asio::ssl::stream_base::client);
  namespace wire = boost::beast::http;
  wire::request<wire::string_body> request { wire::verb::post, "/api/covers/upload", 11 };
  request.set(wire::field::host, "localhost");
  request.set(wire::field::authorization, authorization());
  request.set(wire::field::content_type, "application/json");
  request.keep_alive(false);
  request.body() = body;
  request.chunked(true);
  wire::write(socket, request);
  boost::beast::flat_buffer buffer;
  wire::response<wire::string_body> response;
  wire::read(socket, buffer, response);
  ASSERT_EQ(response.result_int(), 200) << response.body();
  std::ifstream file(path, std::ios::binary);
  ASSERT_TRUE(file.is_open());
  const std::string decoded((std::istreambuf_iterator<char>(file)), {});
  EXPECT_EQ(decoded, std::string("\0\1\2\xfftail", 8));
}

TEST_F(ConfigHttpRoutes, InvalidBase64CoverReturnsBadRequestWithoutCreatingAFile) {
  const auto key = directory.filename().string();
  const auto path = platf::appdata() / "covers" / (key + ".png");
  ASSERT_FALSE(std::filesystem::exists(path));
  auto cleanup = util::fail_guard([&] { std::error_code ec; std::filesystem::remove(path, ec); });
  auto client = connect();
  for (const auto *data : { "!@#$", "A" }) {
    SCOPED_TRACE(data);
    const auto body = nlohmann::json { { "key", key }, { "data", data } }.dump();
    std::shared_ptr<web::Client<web::HTTPS>::Response> response;
    ASSERT_NO_THROW(response = client->request("POST", "/api/covers/upload", body,
                      { { "Content-Type", "application/json" }, { "Authorization", authorization() } }));
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status_code, "400 Bad Request");
    const auto json = nlohmann::json::parse(response->content.string());
    ASSERT_TRUE(json.contains("error"));
    EXPECT_FALSE(json["error"].get<std::string>().empty());
    EXPECT_FALSE(std::filesystem::exists(path));
  }
}

TEST_F(ConfigHttpRoutes, FullLogDownloadStreamsFilesBeyondTheResponseBufferLimit) {
  const auto path = directory / std::filesystem::path(u8"large-日志.log");
  constexpr std::uint64_t length = 65 * 1024 * 1024;
  {
    std::ofstream file(path, std::ios::binary);
    file << "begin";
  }
  std::filesystem::resize_file(path, length);
  // Keep a writer open: downloading the log must not deny active writers.
  std::ofstream active(path, std::ios::binary | std::ios::app);
  ASSERT_TRUE(active.is_open());
  active << "end";
  active.flush();
  const auto old_path = config::sunshine.log_file;
  auto restore = util::fail_guard([&] { config::sunshine.log_file = old_path; });
  config::sunshine.log_file = file_handler::path_to_utf8(path);
  server->config.max_response_buffer_size = 64 * 1024;
  auto client = connect();
  boost::asio::io_context io;
  boost::asio::ssl::context tls(boost::asio::ssl::context::tls_client);
  boost::asio::ssl::stream<boost::asio::ip::tcp::socket> socket(io, tls);
  socket.set_verify_mode(boost::asio::ssl::verify_none);
  socket.lowest_layer().connect({ boost::asio::ip::make_address("127.0.0.1"), bound_port });
  socket.handshake(boost::asio::ssl::stream_base::client);
  namespace wire = boost::beast::http;
  wire::request<wire::empty_body> request { wire::verb::get, "/api/logs", 11 };
  request.set(wire::field::host, "localhost");
  request.set(wire::field::authorization, authorization());
  request.keep_alive(false);
  wire::write(socket, request);
  boost::beast::flat_buffer buffer;
  wire::response_parser<wire::file_body> response;
  response.body_limit(length + 3);
  web::error_code ec;
  response.get().body().open(file_handler::path_to_utf8(directory / "received.log").c_str(), boost::beast::file_mode::write, ec);
  ASSERT_FALSE(ec) << ec.message();
  wire::read(socket, buffer, response, ec);
  ASSERT_FALSE(ec) << ec.message();
  EXPECT_EQ(response.get().result_int(), 200);
  response.get().body().close();
  const auto output = directory / "received.log";
  ASSERT_EQ(std::filesystem::file_size(output), length + 3);
  std::ifstream file(output, std::ios::binary);
  std::string bytes(5, '\0');
  file.read(bytes.data(), bytes.size());
  EXPECT_EQ(bytes, "begin");
  file.seekg(length);
  bytes.resize(3);
  file.read(bytes.data(), bytes.size());
  EXPECT_EQ(bytes, "end");
}

// 恢复默认设置: both POST routes end in a restart of the host, so what these tests cover is every way a request is refused before anything is touched. The state-changing routes use the
// same authenticate() as the rest (a session cookie needs the X-CSRF-Token header: CookieAuthenticatedStateChangeRequiresCsrfHeader in test_session_auth_routes.cpp).
TEST_F(ConfigHttpRoutes, SettingsResetRoutesRefuseARequestThatIsNotAuthenticatedJsonFromThisSite) {
  auto client = connect();
  const web::CaseInsensitiveMultimap json_type { { "Content-Type", "application/json" } };
  for (const auto *path : { "/api/config/reset", "/api/config/reset/restore" }) {
    SCOPED_TRACE(path);
    const auto no_type = client->request("POST", path, "{}", { { "Authorization", authorization() } });
    EXPECT_EQ(no_type->status_code, "400 Bad Request");
    const auto anonymous = client->request("POST", path, "{}", json_type);
    EXPECT_EQ(anonymous->status_code, "401 Unauthorized");
    EXPECT_EQ(nlohmann::json::parse(anonymous->content.string())["code"], "unauthenticated");
    const auto cross_site = client->request("POST", path, "{}", { { "Content-Type", "application/json" }, { "Origin", "https://evil.example" }, { "Authorization", authorization() } });
    EXPECT_EQ(cross_site->status_code, "403 Forbidden");
  }
  const auto listing = client->request("GET", "/api/config/reset");
  EXPECT_EQ(listing->status_code, "401 Unauthorized");
  EXPECT_EQ(client->request("GET", "/api/config/reset", "", { { "Origin", "https://evil.example" } })->status_code, "403 Forbidden");
}

TEST_F(ConfigHttpRoutes, SettingsResetRefusesABodyThatIsNotABooleanChoiceBeforeTouchingAnything) {
  auto client = connect();
  for (const auto *body : { R"({"clear_apps":"yes"})", R"({"clear_apps":1})", "[]", R"("reset")" }) {
    SCOPED_TRACE(body);
    const auto response = client->request("POST", "/api/config/reset", body, { { "Content-Type", "application/json" }, { "Authorization", authorization() } });
    EXPECT_EQ(response->status_code, "400 Bad Request");
    const auto answer = nlohmann::json::parse(response->content.string());
    EXPECT_EQ(answer["status"], false);
    EXPECT_EQ(answer["code"], "bad_request");
  }
  EXPECT_EQ(client->request("POST", "/api/config/reset", "{not json", { { "Content-Type", "application/json" }, { "Authorization", authorization() } })->status_code, "400 Bad Request");
}
