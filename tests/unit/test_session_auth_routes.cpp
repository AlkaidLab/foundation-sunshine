/**
 * @file tests/unit/test_session_auth_routes.cpp
 * @brief End-to-end auth routes over a real TLS listener.
 */

#include "src/config.h"
#include "src/confighttp/auth.h"
#include "src/confighttp/local_auth_token.h"
#include "src/confighttp/ui_layout.h"
#include "src/crypto.h"
#include "src/file_handler.h"
#include "src/http/client.h"
#include "src/httpcommon.h"
#include "src/logging.h"
#include "src/utility.h"

#include <array>
#include <atomic>
#include <boost/asio/ssl.hpp>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <future>
#include <gtest/gtest.h>
#include <mutex>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
  #include "src/platform/windows/misc.h"
  #include <aclapi.h>
  #include <wtsapi32.h>

namespace {
  std::atomic_bool local_auth_test_as_system { false };
  std::atomic_bool local_auth_invalid_user_token { false };
  std::atomic_bool local_auth_no_interactive_user { false };
  std::atomic_uint local_auth_owner_queries { 0 };
  std::atomic_uint local_auth_gui_token_requests { 0 };

  template<class Condition>
  bool wait_for_token_state(Condition condition, std::chrono::milliseconds timeout = std::chrono::seconds(10)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    do {
      if (condition()) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    } while (std::chrono::steady_clock::now() < deadline);
    return condition();
  }
}  // namespace

// The local credential code asks the platform who it runs as.  This test links
// only the HTTP and auth sources. Most tests run as a normal user; a focused
// test also simulates a SYSTEM host with a separate interactive GUI user.
namespace platf {
  bool
  is_running_as_system() {
    return local_auth_test_as_system.load();
  }

  HANDLE
  retrieve_users_token(bool) {
    return nullptr;
  }

  HANDLE
  retrieve_interactive_users_token(bool) {
    ++local_auth_gui_token_requests;
    if (local_auth_invalid_user_token.load()) {
      return CreateEventW(nullptr, FALSE, FALSE, nullptr);
    }
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
      return nullptr;
    }
    return token;
  }

  bool
  query_local_credential_owner(bool &system, HANDLE &token) {
    ++local_auth_owner_queries;
    system = local_auth_test_as_system.load();
    if (system) {
      if (local_auth_no_interactive_user.load()) {
        token = nullptr;
        return true;
      }
      token = retrieve_interactive_users_token(false);
      return token != nullptr;
    }
    return OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) != FALSE;
  }
}  // namespace platf
#endif

// Logging globals normally live in logging.cpp. The focused suite only needs
// the sink-compatible objects so the request handlers' BOOST_LOG calls work.
boost::log::sources::severity_logger<int> verbose(0);
boost::log::sources::severity_logger<int> debug(1);
boost::log::sources::severity_logger<int> info(2);
boost::log::sources::severity_logger<int> warning(3);
boost::log::sources::severity_logger<int> error(4);
boost::log::sources::severity_logger<int> fatal(5);

namespace config {
  sunshine_t sunshine;
}

namespace net {
  using namespace std::literals;

  net_e
  from_address(const std::string_view &view) {
    if (view == "127.0.0.1"sv || view == "::1"sv) {
      return PC;
    }
    if (view.starts_with("10."sv) || view.starts_with("172.16."sv)) {
      return LAN;
    }
    return WAN;
  }

  std::string
  addr_to_normalized_string(boost::asio::ip::address address) {
    return address.to_string();
  }
}  // namespace net

namespace http {
  net::net_e origin_web_ui_allowed = net::WAN;
  bool test_credentials_exist = true;

  int
  save_user_creds(const std::string &, const std::string &username, const std::string &password, bool) {
    config::sunshine.username = username;
    config::sunshine.salt = "route-test-salt";
    config::sunshine.password = util::hex(crypto::hash(password + config::sunshine.salt)).to_string();
    test_credentials_exist = true;
    return 0;
  }

  int
  reload_user_creds(const std::string &) {
    return 0;
  }

  bool
  user_creds_exist(const std::string &) {
    return test_credentials_exist;
  }
}  // namespace http

namespace file_handler {
  std::filesystem::path
  path_from_utf8(const std::string_view path) {
    return std::filesystem::path { std::string { path } };
  }
}  // namespace file_handler

namespace {
  using namespace std::literals;
  using json = nlohmann::json;

  struct cookies_t {
    std::string session;
    std::string csrf;
  };

  std::string
  cookie_name(const std::string_view base) {
    const auto port = config::sunshine.port == 0 ? 47989 : config::sunshine.port;
    auto name = std::string { "__Host-sunshine_" } + std::string { base };
    if (port != 47989) {
      name.append("_");
      name.append(std::to_string(port));
    }
    return name;
  }

  std::string
  cookie_line(const web::ClientResponse &response, const std::string_view name) {
    const auto range = response.header.equal_range("Set-Cookie");
    for (auto header = range.first; header != range.second; ++header) {
      if (header->second.starts_with(name) && header->second.size() > name.size() && header->second[name.size()] == '=') {
        return header->second;
      }
    }
    return {};
  }

  cookies_t
  cookies_from(const web::ClientResponse &response) {
    const auto value_from = [](const std::string &line) {
      const auto end = line.find(';');
      const auto pair = line.substr(0, end);
      const auto equals = pair.find('=');
      return equals == std::string::npos ? std::string {} : pair.substr(equals + 1);
    };
    return {
      .session = value_from(cookie_line(response, cookie_name("session"))),
      .csrf = value_from(cookie_line(response, cookie_name("csrf"))),
    };
  }

  std::string
  cookie_header(const cookies_t &cookies) {
    return cookie_name("session") + "=" + cookies.session + "; " + cookie_name("csrf") + "=" + cookies.csrf;
  }

  class SessionAuthRoutes: public testing::Test {
  protected:
    std::filesystem::path directory;
    std::unique_ptr<confighttp::https_server_t> server;
    std::thread listener;
    unsigned short bound_port = 0;

    std::string previous_username;
    std::string previous_password;
    std::string previous_salt;
    std::string previous_credentials_file;
    int previous_idle = 0;
    int previous_absolute = 0;
    int previous_remember_idle = 0;
    int previous_remember_days = 0;
    std::uint16_t previous_port = 0;
    std::string previous_config_file;
    net::net_e previous_origin = net::WAN;

    void
    SetUp() override {
      previous_username = config::sunshine.username;
      previous_password = config::sunshine.password;
      previous_salt = config::sunshine.salt;
      previous_credentials_file = config::sunshine.credentials_file;
      previous_idle = config::sunshine.session_idle_minutes;
      previous_absolute = config::sunshine.session_absolute_hours;
      previous_remember_idle = config::sunshine.session_remember_idle_minutes;
      previous_remember_days = config::sunshine.session_remember_days;
      previous_port = config::sunshine.port;
      previous_config_file = config::sunshine.config_file;
      previous_origin = http::origin_web_ui_allowed;

      directory = std::filesystem::temp_directory_path() /
                  ("sunshine-session-auth-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
      std::filesystem::create_directories(directory);

      config::sunshine.username = "route-user";
      config::sunshine.salt = "route-test-salt";
      config::sunshine.password = util::hex(crypto::hash("route-password" + config::sunshine.salt)).to_string();
      config::sunshine.config_file = (directory / "sunshine.conf").string();
      config::sunshine.credentials_file = (directory / "credentials.json").string();
      config::sunshine.session_idle_minutes = 30;
      config::sunshine.session_absolute_hours = 12;
      config::sunshine.session_remember_idle_minutes = 7 * 24 * 60;
      config::sunshine.session_remember_days = 30;
      config::sunshine.port = 47989;
      http::origin_web_ui_allowed = net::WAN;
      http::test_credentials_exist = true;
      confighttp::reset_session_state();
      ASSERT_TRUE(confighttp::local_auth_token::initialize());

      const auto credentials = crypto::gen_creds("localhost", 2048);
      std::ofstream(directory / "cert.pem") << credentials.x509;
      std::ofstream(directory / "key.pem") << credentials.pkey;
      server = std::make_unique<confighttp::https_server_t>((directory / "cert.pem").string(), (directory / "key.pem").string());
      confighttp::auth::register_routes(*server);
      confighttp::ui_layout::register_routes(*server);

      server->resource["^/api/test-auth-required$"]["GET"] = [](auto response, auto request) {
        request->remote.address(boost::asio::ip::make_address("192.0.2.1"));
        if (confighttp::authenticate(response, request)) {
          response->write("authenticated");
        }
      };
      server->resource["^/api/test-local-auth-required$"]["GET"] = [](auto response, auto request) {
        if (confighttp::authenticate(response, request)) {
          response->write("authenticated");
        }
      };
      server->resource["^/api/test-local-only$"]["GET"] = [](auto response, auto request) {
        if (confighttp::authenticate(response, request) &&
            confighttp::require_localhost(response, request, "test local access")) {
          response->write("local");
        }
      };
      server->resource["^/api/test-panel-only$"]["GET"] = [](auto response, auto request) {
        if (confighttp::authenticate(response, request) &&
            confighttp::require_local_panel_credential(response, request, "test panel access")) {
          response->write("panel");
        }
      };
      server->resource["^/page-test$"]["GET"] = [](auto response, auto request) {
        request->remote.address(boost::asio::ip::make_address("192.0.2.1"));
        if (confighttp::authenticate(response, request)) {
          response->write("page");
        }
      };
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
      confighttp::reset_session_state();

      config::sunshine.username = previous_username;
      config::sunshine.password = previous_password;
      config::sunshine.salt = previous_salt;
      config::sunshine.credentials_file = previous_credentials_file;
      config::sunshine.config_file = previous_config_file;
      config::sunshine.session_idle_minutes = previous_idle;
      config::sunshine.session_absolute_hours = previous_absolute;
      config::sunshine.session_remember_idle_minutes = previous_remember_idle;
      config::sunshine.session_remember_days = previous_remember_days;
      config::sunshine.port = previous_port;
      http::origin_web_ui_allowed = previous_origin;

      std::error_code ignored;
      std::filesystem::remove_all(directory, ignored);
    }

    std::unique_ptr<web::Client<web::HTTPS>>
    connect(long timeout_content = 5) {
      server->config.address = "127.0.0.1";
      server->config.port = 0;
      server->config.timeout_content = timeout_content;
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

    std::shared_ptr<web::ClientResponse>
    login(web::Client<web::HTTPS> &client, const std::string &username, const std::string &password, bool remember = false) {
      const auto body = json { { "username", username }, { "password", password }, { "remember", remember } }.dump();
      return client.request("POST", "/api/auth/login", body, { { "Content-Type", "application/json" } });
    }

    std::string
    local_token() const {
      std::ifstream input(directory / "local-auth.token");
      return { std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>() };
    }
  };
}  // namespace

TEST_F(SessionAuthRoutes, FolderSharingRequiresTheLocalPanelCredential) {
  server->resource["^/api/test-panel-sharing$"]["GET"] = [](auto response, auto request) {
    if (confighttp::authenticate_file_mapping_panel(response, request)) response->write("ok");
  };
  auto client = connect();
  const std::string path = "/api/test-panel-sharing";
  const std::string header = "X-Sunshine-Local-Token";
  const auto token = local_token();
  ASSERT_EQ(token.size(), 64u);
  const auto cookies = cookies_from(*login(*client, "route-user", "route-password"));
  EXPECT_EQ(client->request("GET", path, "", { { header, token } })->status_code, "200 OK");
  EXPECT_EQ(client->request("GET", path, "", { { "Cookie", cookie_header(cookies) } })->status_code, "403 Forbidden");
  EXPECT_EQ(client->request("GET", path, "", { { header, "invalid" } })->status_code, "403 Forbidden");
  EXPECT_EQ(client->request("GET", path, "", { { header, token }, { "Forwarded", "for=localhost" } })->status_code, "403 Forbidden");
  ASSERT_TRUE(confighttp::local_auth_token::initialize());
  EXPECT_EQ(client->request("GET", path, "", { { header, token } })->status_code, "403 Forbidden");
}

TEST_F(SessionAuthRoutes, PanelOnlyRoutesAdmitTheControlPanelAndNotASignedInLocalBrowser) {
  auto client = connect();
  const std::string path = "/api/test-panel-only";
  const std::string header = "X-Sunshine-Local-Token";
  const auto token = local_token();
  const auto session = cookie_header(cookies_from(*login(*client, "route-user", "route-password")));
  // A browser signed in on this computer is a local request, but it is not the Control Panel.
  EXPECT_EQ(client->request("GET", path, "", { { "Cookie", session } })->status_code, "403 Forbidden");
  EXPECT_EQ(client->request("GET", path, "", { { "Cookie", session }, { header, token } })->status_code, "200 OK");
  EXPECT_EQ(client->request("GET", path, "", { { "Cookie", session }, { header, "invalid" } })->status_code, "403 Forbidden");
  EXPECT_EQ(client->request("GET", path, "", { { "Cookie", session }, { header, token }, { "Forwarded", "for=localhost" } })->status_code, "403 Forbidden");
  // The host rotates the credential when the active console user changes.
  ASSERT_TRUE(confighttp::local_auth_token::initialize());
  EXPECT_EQ(client->request("GET", path, "", { { "Cookie", session }, { header, token } })->status_code, "403 Forbidden");
}

TEST_F(SessionAuthRoutes, LoginSetsHostOnlyCookiesAndSessionEndpointReportsState) {
  auto client = connect();
  auto response = login(*client, "route-user", "route-password");
  ASSERT_EQ(response->status_code, "200 OK") << response->content.string();

  const auto cookies = cookies_from(*response);
  ASSERT_EQ(cookies.session.size(), 64u);
  ASSERT_EQ(cookies.csrf.size(), 64u);

  const auto session_line = cookie_line(*response, cookie_name("session"));
  EXPECT_NE(session_line.find("HttpOnly"), std::string::npos);
  EXPECT_NE(session_line.find("Secure"), std::string::npos);
  EXPECT_NE(session_line.find("SameSite=Strict"), std::string::npos);
  EXPECT_NE(session_line.find("Path=/"), std::string::npos);
  EXPECT_EQ(session_line.find("Domain="), std::string::npos);

  const auto csrf_line = cookie_line(*response, cookie_name("csrf"));
  EXPECT_EQ(csrf_line.find("HttpOnly"), std::string::npos);
  EXPECT_NE(csrf_line.find("Secure"), std::string::npos);

  const auto login_body = json::parse(response->content.string());
  const auto session = client->request("GET", "/api/auth/session", "", { { "Cookie", cookie_header(cookies) } });
  ASSERT_EQ(session->status_code, "200 OK");
  const auto body = json::parse(session->content.string());
  EXPECT_TRUE(body["authenticated"]);
  EXPECT_EQ(body["username"], "route-user");
  EXPECT_EQ(body["session_id"], login_body["session_id"]);
  // the page may read the names of this host's cookies from here (they carry the service port unless it is the default)
  EXPECT_EQ(body["session_cookie"], cookie_name("session"));
  EXPECT_EQ(body["csrf_cookie"], cookie_name("csrf"));
  EXPECT_TRUE(body.contains("created_at"));
  EXPECT_TRUE(body.contains("expires_at"));
  EXPECT_EQ(body.dump().find(cookies.session), std::string::npos);
}

TEST_F(SessionAuthRoutes, RememberMeSurvivesRestartAndRotatesThePersistentCookie) {
  auto client = connect();
  const auto response = login(*client, "route-user", "route-password", true);
  ASSERT_EQ(response->status_code, "200 OK");
  const auto cookies = cookies_from(*response);
  const auto old_body = json::parse(response->content.string());

  {
    std::ifstream persisted(directory / "web-ui-sessions.json");
    const std::string contents((std::istreambuf_iterator<char>(persisted)), std::istreambuf_iterator<char>());
    EXPECT_EQ(contents.find(cookies.session), std::string::npos);
    EXPECT_EQ(contents.find(cookies.csrf), std::string::npos);
  }

  // Resetting only the in-memory state models a host restart while preserving
  // the restricted durable record.
  confighttp::reset_session_state();
  const auto resumed = client->request("GET", "/api/auth/session", "", { { "Cookie", cookie_header(cookies) } });
  ASSERT_EQ(resumed->status_code, "200 OK") << resumed->content.string();
  const auto resumed_cookies = cookies_from(*resumed);
  const auto resumed_body = json::parse(resumed->content.string());
  EXPECT_TRUE(resumed_body["authenticated"]);
  EXPECT_TRUE(resumed_body["remember"]);
  EXPECT_NE(resumed_cookies.session, cookies.session);
  EXPECT_NE(resumed_body["session_id"], old_body["session_id"]);
  EXPECT_EQ(resumed->header.count("Set-Cookie"), 2u);

  // The previous identifier keeps authenticating for a short grace window so
  // requests that were already in flight when the rotation landed survive it.
  const auto old_session = client->request("GET", "/api/auth/session", "", { { "Cookie", cookie_header(cookies) } });
  EXPECT_TRUE(json::parse(old_session->content.string())["authenticated"]);
}

TEST_F(SessionAuthRoutes, RequestsInFlightAcrossARotationKeepAuthenticating) {
  // The Web UI fires a batch of API calls around the session check. A rotation
  // that lands in the middle of that batch must not turn the calls that still
  // carry the previous cookie into 401s, or the shell bounces between the home
  // page and /login forever (issue #1561).
  auto client = connect();
  const auto response = login(*client, "route-user", "route-password", true);
  ASSERT_EQ(response->status_code, "200 OK");
  const auto cookies = cookies_from(*response);

  const auto session = client->request("GET", "/api/auth/session", "", { { "Cookie", cookie_header(cookies) } });
  ASSERT_EQ(session->status_code, "200 OK");
  const auto rotated = cookies_from(*session);
  EXPECT_NE(rotated.session, cookies.session);

  // A call that left the browser before the rotation landed still carries the
  // previous cookie and is honored for the grace window.
  const auto in_flight = client->request("GET", "/api/auth/sessions", "", { { "Cookie", cookie_header(cookies) } });
  EXPECT_EQ(in_flight->status_code, "200 OK") << in_flight->content.string();

  // The replacement cookie authenticates as well.
  const auto with_new = client->request("GET", "/api/auth/sessions", "", { { "Cookie", cookie_header(rotated) } });
  EXPECT_EQ(with_new->status_code, "200 OK") << with_new->content.string();
}

TEST_F(SessionAuthRoutes, HomeLayoutDocumentRoundTrip) {
  auto client = connect();
  const auto response = login(*client, "route-user", "route-password");
  ASSERT_EQ(response->status_code, "200 OK");
  const auto cookies = cookies_from(*response);

  // Nothing saved yet: the contract's answer is 204 and the client keeps its local copy.
  const auto empty = client->request("GET", "/api/ui/home-layout", "", { { "Cookie", cookie_header(cookies) } });
  EXPECT_EQ(empty->status_code, "204 No Content");

  const std::string document = R"({"v":1,"at":42,"layout":{"tiles":[{"key":"host","size":"M"}]},"stacks":{"members":[]}})";
  const auto saved = client->request("PUT", "/api/ui/home-layout", document,
    { { "Content-Type", "application/json" }, { "Cookie", cookie_header(cookies) }, { "X-CSRF-Token", cookies.csrf } });
  ASSERT_EQ(saved->status_code, "200 OK");

  const auto read = client->request("GET", "/api/ui/home-layout", "", { { "Cookie", cookie_header(cookies) } });
  ASSERT_EQ(read->status_code, "200 OK");
  EXPECT_EQ(json::parse(read->content.string()), json::parse(document));

  // A document outside the contract is refused instead of stored.
  const auto invalid = client->request("PUT", "/api/ui/home-layout", R"({"v":2,"at":42,"layout":{}})",
    { { "Content-Type", "application/json" }, { "Cookie", cookie_header(cookies) }, { "X-CSRF-Token", cookies.csrf } });
  EXPECT_EQ(invalid->status_code, "400 Bad Request");

  // A state change without the CSRF header is refused like every other write.
  const auto without_csrf = client->request("PUT", "/api/ui/home-layout", document,
    { { "Content-Type", "application/json" }, { "Cookie", cookie_header(cookies) } });
  EXPECT_EQ(without_csrf->status_code, "403 Forbidden");

  // A stored document whose stacks is not an object is outside the contract: 204, not 200.
  {
    std::ofstream stored(directory / "ui-home-layout.json", std::ios::binary | std::ios::trunc);
    stored << R"({"v":1,"at":42,"layout":{},"stacks":[]})";
  }
  const auto mismatched = client->request("GET", "/api/ui/home-layout", "", { { "Cookie", cookie_header(cookies) } });
  EXPECT_EQ(mismatched->status_code, "204 No Content");

  // A request without a session sees 401, never the document.
  const auto denied = client->request("GET", "/api/ui/home-layout", "", {});
  EXPECT_EQ(denied->status_code, "401 Unauthorized");
}

TEST_F(SessionAuthRoutes, CookieNamesAreScopedToTheServicePort) {
  config::sunshine.port = 47989;
  auto client = connect();
  const auto first = login(*client, "route-user", "route-password", true);
  ASSERT_EQ(first->status_code, "200 OK");
  const auto first_cookies = cookies_from(*first);
  const auto first_session_name = cookie_name("session");
  EXPECT_NE(cookie_line(*first, first_session_name).find(first_session_name + "="), std::string::npos);

  config::sunshine.port = 47990;
  const auto second = login(*client, "route-user", "route-password", true);
  ASSERT_EQ(second->status_code, "200 OK");
  const auto second_cookies = cookies_from(*second);
  const auto second_session_name = cookie_name("session");
  EXPECT_NE(cookie_line(*second, second_session_name).find(second_session_name + "="), std::string::npos);
  EXPECT_NE(first_session_name, second_session_name);

  const auto first_cookie_header = first_session_name + "=" + first_cookies.session + "; " +
                                   "__Host-sunshine_csrf=" + first_cookies.csrf;
  const auto first_on_second_instance = client->request("GET", "/api/auth/session", "", { { "Cookie", first_cookie_header } });
  EXPECT_FALSE(json::parse(first_on_second_instance->content.string())["authenticated"]);

  const auto second_on_second_instance = client->request("GET", "/api/auth/session", "", { { "Cookie", cookie_header(second_cookies) } });
  EXPECT_TRUE(json::parse(second_on_second_instance->content.string())["authenticated"]);
}

TEST_F(SessionAuthRoutes, BrowserSessionDoesNotSurviveRestart) {
  auto client = connect();
  const auto response = login(*client, "route-user", "route-password");
  ASSERT_EQ(response->status_code, "200 OK");
  const auto cookies = cookies_from(*response);

  confighttp::reset_session_state();
  const auto after_restart = client->request("GET", "/api/auth/session", "", { { "Cookie", cookie_header(cookies) } });
  ASSERT_EQ(after_restart->status_code, "200 OK");
  EXPECT_FALSE(json::parse(after_restart->content.string())["authenticated"]);
}

TEST_F(SessionAuthRoutes, WrongUserAndWrongPasswordReturnTheSameBody) {
  auto client = connect();
  const auto wrong_user = login(*client, "nobody", "route-password");
  const auto wrong_password = login(*client, "route-user", "wrong-password");

  EXPECT_EQ(wrong_user->status_code, "401 Unauthorized");
  EXPECT_EQ(wrong_password->status_code, "401 Unauthorized");
  EXPECT_EQ(wrong_user->content.string(), wrong_password->content.string());
  EXPECT_EQ(wrong_user->header.count("WWW-Authenticate"), 0u);
  EXPECT_EQ(wrong_user->header.count("Set-Cookie"), 0u);
}

TEST_F(SessionAuthRoutes, BasicAndSessionLoginSharePasswordFailureLimits) {
  auto client = connect();
  const web::CaseInsensitiveMultimap wrong_basic {
    { "Authorization", "Basic cm91dGUtdXNlcjp3cm9uZy1wYXNzd29yZA==" },
  };
  const web::CaseInsensitiveMultimap correct_basic {
    { "Authorization", "Basic cm91dGUtdXNlcjpyb3V0ZS1wYXNzd29yZA==" },
  };

  EXPECT_EQ(client->request("GET", "/api/test-auth-required", "", correct_basic)->status_code, "200 OK");
  for (int attempt = 0; attempt < 5; ++attempt) {
    EXPECT_EQ(client->request("GET", "/api/test-auth-required", "", wrong_basic)->status_code, "401 Unauthorized");
  }
  const auto blocked = client->request("GET", "/api/test-auth-required", "", correct_basic);
  EXPECT_EQ(blocked->status_code, "429 Too Many Requests");
  EXPECT_EQ(blocked->header.count("Retry-After"), 1u);
  EXPECT_EQ(json::parse(blocked->content.string())["code"], "rate_limited");
  EXPECT_EQ(login(*client, "route-user", "route-password")->status_code, "429 Too Many Requests");

  confighttp::reset_session_state();
  for (int attempt = 0; attempt < 5; ++attempt) {
    EXPECT_EQ(login(*client, "route-user", "wrong-password")->status_code, "401 Unauthorized");
  }
  EXPECT_EQ(client->request("GET", "/api/test-auth-required", "", correct_basic)->status_code, "429 Too Many Requests");
}

TEST_F(SessionAuthRoutes, ConcurrentBasicAttemptsRespectTheFailureLimit) {
  // Each request waits at the handler before authentication. Reaching this
  // gate from all clients proves the server dispatches handlers concurrently.
  struct concurrent_gate_t {
    std::mutex mutex;
    std::condition_variable ready;
    int arrivals = 0;
    std::chrono::steady_clock::time_point deadline;

    bool arrive() {
      std::unique_lock lock(mutex);
      ++arrivals;
      ready.notify_all();
      return ready.wait_until(lock, deadline, [this] { return arrivals == 8; });
    }
  };
  auto gate = std::make_shared<concurrent_gate_t>();
  server->config.thread_pool_size = 8;
  server->resource["^/api/test-concurrent-auth$"]["GET"] = [gate](auto response, auto request) {
    request->remote.address(boost::asio::ip::make_address("192.0.2.1"));
    if (!gate->arrive()) {
      response->write(web::StatusCode::service_unavailable);
      return;
    }
    if (confighttp::authenticate(response, request)) {
      response->write("authenticated");
    }
  };
  auto client = connect(15);
  const web::CaseInsensitiveMultimap wrong_basic {
    { "Authorization", "Basic cm91dGUtdXNlcjp3cm9uZy1wYXNzd29yZA==" },
  };
  for (int attempt = 0; attempt < 4; ++attempt) {
    ASSERT_EQ(client->request("GET", "/api/test-auth-required", "", wrong_basic)->status_code, "401 Unauthorized");
  }

  {
    std::lock_guard lock(gate->mutex);
    gate->deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  }
  std::promise<void> start;
  const auto ready = start.get_future().share();
  std::vector<std::future<std::string>> attempts;
  for (int attempt = 0; attempt < 8; ++attempt) {
    attempts.push_back(std::async(std::launch::async, [this, &wrong_basic, ready] {
      web::Client<web::HTTPS> concurrent_client("127.0.0.1:" + std::to_string(bound_port), false);
      concurrent_client.config.timeout = 20;
      concurrent_client.config.timeout_connect = 20;
      ready.wait();
      return concurrent_client.request("GET", "/api/test-concurrent-auth", "", wrong_basic)->status_code;
    }));
  }
  start.set_value();
  int rejected = 0;
  int throttled = 0;
  for (auto &attempt : attempts) {
    const auto status = attempt.get();
    rejected += status == "401 Unauthorized";
    throttled += status == "429 Too Many Requests";
  }
  EXPECT_EQ(rejected, 1);
  EXPECT_EQ(throttled, 7);
  {
    std::lock_guard lock(gate->mutex);
    EXPECT_EQ(gate->arrivals, 8);
  }
}

TEST_F(SessionAuthRoutes, NavigationRedirectsToLoginWhileApiReturnsJson) {
  auto client = connect();

  const auto api = client->request("GET", "/api/test-auth-required");
  EXPECT_EQ(api->status_code, "401 Unauthorized");
  const auto api_body = json::parse(api->content.string());
  EXPECT_EQ(api_body["code"], "unauthenticated");
  EXPECT_EQ(api->header.count("WWW-Authenticate"), 0u);

  const auto page = client->request("GET", "/page-test");
  EXPECT_EQ(page->status_code, "303 See Other");
  ASSERT_NE(page->header.find("Location"), page->header.end());
  EXPECT_EQ(page->header.find("Location")->second, "/login?next=%2Fpage-test");
}

TEST_F(SessionAuthRoutes, BasicCredentialsStillAuthenticateApiClientsWithoutAChallenge) {
  auto client = connect();
  const auto good = client->request("GET", "/api/test-auth-required", "",
    { { "Authorization", "Basic cm91dGUtdXNlcjpyb3V0ZS1wYXNzd29yZA==" } });
  EXPECT_EQ(good->status_code, "200 OK");
  EXPECT_EQ(good->content.string(), "authenticated");

  const auto bad = client->request("GET", "/api/test-auth-required", "",
    { { "Authorization", "Basic cm91dGUtdXNlcjp3cm9uZy1wYXNzd29yZA==" } });
  EXPECT_EQ(bad->status_code, "401 Unauthorized");
  EXPECT_EQ(bad->header.count("WWW-Authenticate"), 0u);
}

TEST_F(SessionAuthRoutes, LocalTokenRemainsUsableDuringBasicPasswordBackoff) {
  auto client = connect();
  const auto token = local_token();
  ASSERT_EQ(token.size(), 64u);
  const std::string wrong_basic = "Basic cm91dGUtdXNlcjp3cm9uZy1wYXNzd29yZA==";
  const std::string correct_basic = "Basic cm91dGUtdXNlcjpyb3V0ZS1wYXNzd29yZA==";
  const auto login_response = login(*client, "route-user", "route-password");
  ASSERT_EQ(login_response->status_code, "200 OK");
  const auto cookies = cookies_from(*login_response);

  for (int attempt = 0; attempt < 5; ++attempt) {
    EXPECT_EQ(client->request("GET", "/api/test-local-auth-required", "",
      { { "Authorization", wrong_basic } })->status_code, "401 Unauthorized");
  }
  EXPECT_EQ(client->request("GET", "/api/test-local-auth-required", "",
    { { "Authorization", correct_basic } })->status_code, "429 Too Many Requests");
  EXPECT_EQ(client->request("GET", "/api/test-local-auth-required", "",
    { { "Authorization", wrong_basic }, { "X-Sunshine-Local-Token", token } })->status_code, "200 OK");
  EXPECT_EQ(client->request("GET", "/api/test-local-auth-required", "",
    { { "Authorization", wrong_basic }, { "X-Sunshine-Local-Token", std::string(64, '0') } })->status_code,
    "429 Too Many Requests");
  EXPECT_EQ(client->request("GET", "/api/test-local-auth-required", "",
    { { "Authorization", wrong_basic }, { "X-Sunshine-Local-Token", token }, { "X-Forwarded-For", "192.0.2.1" } })->status_code,
    "429 Too Many Requests");
  EXPECT_EQ(client->request("POST", "/api/auth/logout", "",
    { { "Cookie", cookie_header(cookies) }, { "Authorization", wrong_basic }, { "X-Sunshine-Local-Token", token } })->status_code,
    "403 Forbidden");
  const auto reset = client->request("POST", "/api/auth/password/reset",
    json { { "new_password", "reset-route-password" } }.dump(),
    { { "Content-Type", "application/json" }, { "Authorization", wrong_basic }, { "X-Sunshine-Local-Token", token } });
  EXPECT_EQ(reset->status_code, "200 OK") << reset->content.string();
}

TEST_F(SessionAuthRoutes, LoopbackRequiresTheLocalTokenAndAcceptsItConstantTime) {
  auto client = connect();
  const auto without_token = client->request("GET", "/api/test-local-auth-required");
  EXPECT_EQ(without_token->status_code, "401 Unauthorized");

  const auto token = local_token();
  ASSERT_EQ(token.size(), 64u);
  const auto with_token = client->request("GET", "/api/test-local-auth-required", "",
    { { "X-Sunshine-Local-Token", token } });
  EXPECT_EQ(with_token->status_code, "200 OK");
  EXPECT_EQ(with_token->content.string(), "authenticated");

  const auto wrong_token = client->request("GET", "/api/test-local-auth-required", "",
    { { "X-Sunshine-Local-Token", std::string(64, '0') } });
  EXPECT_EQ(wrong_token->status_code, "401 Unauthorized");
}

TEST_F(SessionAuthRoutes, ForwardedRequestsCannotClaimLoopbackPrivileges) {
  auto client = connect();
  const auto token = local_token();
  ASSERT_EQ(token.size(), 64u);
  const web::CaseInsensitiveMultimap local { { "X-Sunshine-Local-Token", token } };
  EXPECT_EQ(client->request("GET", "/api/test-local-only", "", local)->status_code, "200 OK");
  const auto local_session = client->request("GET", "/api/auth/session", "", local);
  ASSERT_EQ(local_session->status_code, "200 OK");
  const auto local_body = json::parse(local_session->content.string());
  EXPECT_TRUE(local_body["authenticated"]);
  EXPECT_TRUE(local_body["local"]);

  for (const auto *header : { "Forwarded", "X-Forwarded-For", "X-Real-IP" }) {
    const web::CaseInsensitiveMultimap forwarded_token {
      { "X-Sunshine-Local-Token", token }, { header, "192.0.2.1" }
    };
    EXPECT_EQ(client->request("GET", "/api/test-local-auth-required", "", forwarded_token)->status_code, "401 Unauthorized");
    const auto forwarded_session = client->request("GET", "/api/auth/session", "", forwarded_token);
    ASSERT_EQ(forwarded_session->status_code, "200 OK");
    const auto session_body = json::parse(forwarded_session->content.string());
    EXPECT_FALSE(session_body["authenticated"]);
    EXPECT_FALSE(session_body.value("local", false));

    const web::CaseInsensitiveMultimap forwarded_basic {
      { "Authorization", "Basic cm91dGUtdXNlcjpyb3V0ZS1wYXNzd29yZA==" }, { header, "192.0.2.1" }
    };
    EXPECT_EQ(client->request("GET", "/api/test-local-only", "", forwarded_basic)->status_code, "403 Forbidden");
    EXPECT_EQ(client->request("GET", "/api/test-local-auth-required", "", forwarded_basic)->status_code, "200 OK");

    http::origin_web_ui_allowed = net::LAN;
    EXPECT_EQ(client->request("GET", "/api/test-local-auth-required", "", forwarded_basic)->status_code, "403 Forbidden");
    http::origin_web_ui_allowed = net::PC;
    EXPECT_EQ(client->request("GET", "/api/test-local-auth-required", "", forwarded_basic)->status_code, "403 Forbidden");
    http::origin_web_ui_allowed = net::WAN;
  }
}

TEST_F(SessionAuthRoutes, PasswordResetRequiresTheLocalTokenAndRevokesSessions) {
  auto client = connect();
  const auto login_response = login(*client, "route-user", "route-password");
  ASSERT_EQ(login_response->status_code, "200 OK");
  const auto cookies = cookies_from(*login_response);

  const auto body = json { { "new_password", "reset-route-password" } }.dump();
  const auto without_token = client->request("POST", "/api/auth/password/reset", body,
    { { "Content-Type", "application/json" } });
  EXPECT_EQ(without_token->status_code, "401 Unauthorized");

  const auto with_token = client->request("POST", "/api/auth/password/reset", body,
    { { "Content-Type", "application/json" },
      { "X-Sunshine-Local-Token", local_token() } });
  ASSERT_EQ(with_token->status_code, "200 OK") << with_token->content.string();
  EXPECT_TRUE(json::parse(with_token->content.string())["status"]);

  const auto old_session = client->request("GET", "/api/auth/session", "",
    { { "Cookie", cookie_header(cookies) } });
  EXPECT_FALSE(json::parse(old_session->content.string())["authenticated"]);
  EXPECT_EQ(login(*client, "route-user", "reset-route-password")->status_code, "200 OK");
}

TEST_F(SessionAuthRoutes, SessionProbeReportsSignedOutOnLoopbackWithoutCredentials) {
  auto client = connect();
  const auto response = client->request("GET", "/api/auth/session");
  ASSERT_EQ(response->status_code, "200 OK");
  const auto body = json::parse(response->content.string());
  EXPECT_FALSE(body["authenticated"]);
  EXPECT_FALSE(body["setup_required"]);
}

TEST_F(SessionAuthRoutes, LocalTokenRotationInvalidatesThePreviousValue) {
  const auto previous = local_token();
  ASSERT_TRUE(confighttp::local_auth_token::initialize());
  const auto current = local_token();
  ASSERT_EQ(current.size(), 64u);
  EXPECT_NE(current, previous);
  EXPECT_FALSE(confighttp::local_auth_token::matches(previous));
  EXPECT_TRUE(confighttp::local_auth_token::matches(current));
}

#ifdef _WIN32
TEST_F(SessionAuthRoutes, UserModeCredentialDoesNotPollItsOwner) {
  const auto stop = util::fail_guard([] { confighttp::local_auth_token::stop_monitor(); });
  const auto token = local_token();
  const auto queries = local_auth_owner_queries.load();
  confighttp::local_auth_token::start_monitor();
  std::this_thread::sleep_for(std::chrono::milliseconds(3200));
  EXPECT_TRUE(confighttp::local_auth_token::matches(token));
  EXPECT_EQ(local_auth_owner_queries.load(), queries);
}

TEST_F(SessionAuthRoutes, StaleSystemIdentityIsCheckedBeforeAcceptingTheToken) {
  local_auth_test_as_system.store(true);
  const auto reset = util::fail_guard([] {
    confighttp::local_auth_token::stop_monitor();
    local_auth_no_interactive_user.store(false);
    local_auth_test_as_system.store(false);
  });
  ASSERT_TRUE(confighttp::local_auth_token::initialize());
  const auto previous = local_token();
  const auto queries = local_auth_owner_queries.load();
  local_auth_no_interactive_user.store(true);
  // No monitor notification: only a matching request should trigger a WTS check.
  std::this_thread::sleep_for(std::chrono::milliseconds(3200));
  EXPECT_FALSE(confighttp::local_auth_token::matches("invalid"));
  EXPECT_EQ(local_auth_owner_queries.load(), queries);
  EXPECT_FALSE(confighttp::local_auth_token::matches(previous));
  EXPECT_EQ(local_auth_owner_queries.load(), queries + 1);
  // The test runner is an ordinary user and cannot publish a SYSTEM-only
  // file on every machine. Either way the old value must stay revoked. Once
  // the user returns, the monitor must publish a usable, different value.
  local_auth_no_interactive_user.store(false);
  EXPECT_FALSE(confighttp::local_auth_token::matches(previous));
  confighttp::local_auth_token::start_monitor();
  EXPECT_TRUE(wait_for_token_state([&] {
    const auto current = local_token();
    return current != previous && confighttp::local_auth_token::matches(current);
  }));
  EXPECT_FALSE(confighttp::local_auth_token::matches(previous));
}

TEST_F(SessionAuthRoutes, LocalTokenRecoversAfterIdentityQueryFailure) {
  local_auth_test_as_system.store(true);
  const auto reset = util::fail_guard([] {
    confighttp::local_auth_token::stop_monitor();
    local_auth_invalid_user_token.store(false);
    local_auth_test_as_system.store(false);
  });
  ASSERT_TRUE(confighttp::local_auth_token::initialize());
  const auto previous = local_token();
  local_auth_invalid_user_token.store(true);
  confighttp::local_auth_token::start_monitor();

  ASSERT_TRUE(wait_for_token_state([&] { return !confighttp::local_auth_token::matches(previous); }));
  local_auth_invalid_user_token.store(false);
  ASSERT_TRUE(wait_for_token_state([&] {
    const auto current = local_token();
    return current != previous && confighttp::local_auth_token::matches(current);
  }));
}

TEST_F(SessionAuthRoutes, SessionNotificationRechecksTheOwnerBeforeThePollingInterval) {
  local_auth_test_as_system.store(true);
  const auto reset = util::fail_guard([] {
    confighttp::local_auth_token::stop_monitor();
    local_auth_test_as_system.store(false);
  });
  ASSERT_TRUE(confighttp::local_auth_token::initialize());
  const auto previous = local_token();
  const auto before_start = local_auth_owner_queries.load();
  confighttp::local_auth_token::start_monitor();
  ASSERT_TRUE(wait_for_token_state([&] { return local_auth_owner_queries.load() > before_start; }));

  HWND window = nullptr;
  DWORD pid = 0;
  do {
    window = FindWindowExW(HWND_MESSAGE, window, L"SunshineLocalCredentialMonitor", nullptr);
    ASSERT_NE(window, nullptr);
    GetWindowThreadProcessId(window, &pid);
  } while (pid != GetCurrentProcessId());
  const auto queries = local_auth_owner_queries.load();
  ASSERT_TRUE(PostMessageW(window, WM_WTSSESSION_CHANGE, WTS_SESSION_UNLOCK, 0));
  EXPECT_TRUE(wait_for_token_state([&] { return local_auth_owner_queries.load() > queries; }, std::chrono::seconds(2)));
  EXPECT_TRUE(confighttp::local_auth_token::matches(previous));
  confighttp::local_auth_token::stop_monitor();
  EXPECT_FALSE(confighttp::local_auth_token::matches(previous));
}

TEST_F(SessionAuthRoutes, SystemHostGrantsTheInteractiveGuiUserAccessToTheLocalToken) {
  local_auth_test_as_system.store(true);
  local_auth_gui_token_requests.store(0);
  const auto reset = util::fail_guard([] { local_auth_test_as_system.store(false); });

  // The capture-user stub returns no token. The GUI user must still receive
  // a DACL entry, as it can live in another Windows session from the core.
  ASSERT_TRUE(confighttp::local_auth_token::initialize());
  EXPECT_GT(local_auth_gui_token_requests.load(), 0U);

  HANDLE process_token = nullptr;
  ASSERT_TRUE(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &process_token));
  const auto close_token = util::fail_guard([&] { CloseHandle(process_token); });
  DWORD token_size = 0;
  GetTokenInformation(process_token, TokenUser, nullptr, 0, &token_size);
  ASSERT_GT(token_size, 0U);
  std::vector<BYTE> token_data(token_size);
  ASSERT_TRUE(GetTokenInformation(process_token, TokenUser, token_data.data(), token_size, &token_size));
  const auto *user = reinterpret_cast<const TOKEN_USER *>(token_data.data());

  auto path = (directory / "local-auth.token").wstring();
  PACL dacl = nullptr;
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  ASSERT_EQ(GetNamedSecurityInfoW(path.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
              nullptr, nullptr, &dacl, nullptr, &descriptor),
    ERROR_SUCCESS);
  const auto free_descriptor = util::fail_guard([&] { LocalFree(descriptor); });
  ASSERT_NE(dacl, nullptr);

  ACL_SIZE_INFORMATION info {};
  ASSERT_TRUE(GetAclInformation(dacl, &info, sizeof(info), AclSizeInformation));
  bool user_can_read = false;
  for (DWORD index = 0; index < info.AceCount; ++index) {
    void *raw_ace = nullptr;
    ASSERT_TRUE(GetAce(dacl, index, &raw_ace));
    const auto *header = static_cast<const ACE_HEADER *>(raw_ace);
    if (header->AceType != ACCESS_ALLOWED_ACE_TYPE) {
      continue;
    }
    const auto *ace = static_cast<const ACCESS_ALLOWED_ACE *>(raw_ace);
    if (EqualSid(const_cast<DWORD *>(&ace->SidStart), user->User.Sid) &&
        (ace->Mask & (GENERIC_READ | FILE_READ_DATA)) != 0) {
      user_can_read = true;
    }
  }
  EXPECT_TRUE(user_can_read);

  const auto token = local_token();
  ASSERT_EQ(token.size(), 64U);
  auto client = connect();
  const auto response = client->request("GET", "/api/test-local-auth-required", "",
    { { "X-Sunshine-Local-Token", token } });
  EXPECT_EQ(response->status_code, "200 OK");
}
#endif

TEST_F(SessionAuthRoutes, SetupRunsOnlyWhileNoCredentialsExist) {
  auto client = connect();
  config::sunshine.username.clear();
  config::sunshine.password.clear();
  config::sunshine.salt.clear();
  http::test_credentials_exist = false;
  config::sunshine.credentials_file = (directory / "new-credentials.json").string();

  const auto short_password = client->request("POST", "/api/auth/setup",
    json { { "username", "new-user" }, { "password", "short" } }.dump(),
    { { "Content-Type", "application/json" } });
  EXPECT_EQ(short_password->status_code, "400 Bad Request");

  const auto setup = client->request("POST", "/api/auth/setup",
    json { { "username", "new-user" }, { "password", "twelve-chars!" } }.dump(),
    { { "Content-Type", "application/json" } });
  ASSERT_EQ(setup->status_code, "200 OK") << setup->content.string();
  EXPECT_EQ(config::sunshine.username, "new-user");
  EXPECT_FALSE(cookies_from(*setup).session.empty());

  const auto second = client->request("POST", "/api/auth/setup",
    json { { "username", "another" }, { "password", "twelve-chars!" } }.dump(),
    { { "Content-Type", "application/json" } });
  EXPECT_EQ(second->status_code, "409 Conflict");
}

TEST_F(SessionAuthRoutes, PasswordChangeRevokesOtherSessionsAndKeepsCurrent) {
  auto client = connect();
  const auto first = login(*client, "route-user", "route-password");
  const auto second = login(*client, "route-user", "route-password");
  ASSERT_EQ(first->status_code, "200 OK");
  ASSERT_EQ(second->status_code, "200 OK");
  const auto first_cookies = cookies_from(*first);
  const auto second_body = json::parse(second->content.string());

  const auto change = client->request("POST", "/api/auth/password",
    json { { "current_password", "route-password" }, { "new_password", "new-route-password" } }.dump(),
    { { "Content-Type", "application/json" },
      { "Cookie", cookie_header(first_cookies) },
      { "X-CSRF-Token", first_cookies.csrf } });
  ASSERT_EQ(change->status_code, "200 OK") << change->content.string();
  const auto change_body = json::parse(change->content.string());
  ASSERT_TRUE(change_body.contains("session_id"));
  const auto change_cookies = cookies_from(*change);
  EXPECT_FALSE(change_cookies.session.empty());
  EXPECT_NE(change_cookies.session, first_cookies.session);

  const auto listed = client->request("GET", "/api/auth/sessions", "", { { "Cookie", cookie_header(change_cookies) } });
  ASSERT_EQ(listed->status_code, "200 OK");
  const auto list_body = json::parse(listed->content.string());
  bool has_first = false;
  bool has_second = false;
  for (const auto &session : list_body["sessions"]) {
    has_first = has_first || session["id"] == change_body["session_id"];
    has_second = has_second || session["id"] == second_body["session_id"];
  }
  EXPECT_TRUE(has_first);
  EXPECT_FALSE(has_second);

  EXPECT_EQ(login(*client, "route-user", "route-password")->status_code, "401 Unauthorized");
  EXPECT_EQ(login(*client, "route-user", "new-route-password")->status_code, "200 OK");
}

TEST_F(SessionAuthRoutes, AuthenticatedNavigationToLoginDoesNotLoop) {
  auto client = connect();
  auto login_res = login(*client, "route-user", "route-password");
  ASSERT_EQ(login_res->status_code, "200 OK");
  const auto cookies = cookies_from(*login_res);

  // Authenticated user visits /login: must redirect to "/" or home, NOT loop back to "/login"
  const auto res1 = client->request("GET", "/login", "", { { "Cookie", cookie_header(cookies) } });
  EXPECT_EQ(res1->status_code, "303 See Other");
  ASSERT_NE(res1->header.find("Location"), res1->header.end());
  EXPECT_NE(res1->header.find("Location")->second, "/login");
  EXPECT_EQ(res1->header.find("Location")->second, "/");

  // Authenticated user visits /login?next=%2Fapps: must redirect to "/apps", NOT "/login?next=%2Fapps"
  const auto res2 = client->request("GET", "/login?next=%2Fapps", "", { { "Cookie", cookie_header(cookies) } });
  EXPECT_EQ(res2->status_code, "303 See Other");
  ASSERT_NE(res2->header.find("Location"), res2->header.end());
  EXPECT_EQ(res2->header.find("Location")->second, "/apps");
}

TEST_F(SessionAuthRoutes, PasswordChangeEnforcesRateLimiting) {
  auto client = connect();
  auto login_res = login(*client, "route-user", "route-password");
  ASSERT_EQ(login_res->status_code, "200 OK");
  const auto cookies = cookies_from(*login_res);

  for (int attempt = 0; attempt != 5; ++attempt) {
    auto res = client->request("POST", "/api/auth/password",
      json { { "current_password", "wrong-password" }, { "new_password", "new-route-password" } }.dump(),
      { { "Content-Type", "application/json" },
        { "Cookie", cookie_header(cookies) },
        { "X-CSRF-Token", cookies.csrf } });
    EXPECT_EQ(res->status_code, "401 Unauthorized");
  }

  // The 6th attempt should be blocked with 429 Too Many Requests
  auto res_blocked = client->request("POST", "/api/auth/password",
    json { { "current_password", "wrong-password" }, { "new_password", "new-route-password" } }.dump(),
    { { "Content-Type", "application/json" },
      { "Cookie", cookie_header(cookies) },
      { "X-CSRF-Token", cookies.csrf } });
  EXPECT_EQ(res_blocked->status_code, "429 Too Many Requests");
}

TEST_F(SessionAuthRoutes, PasswordChangeRotatesSessionIdentifier) {
  auto client = connect();
  auto login_res = login(*client, "route-user", "route-password");
  ASSERT_EQ(login_res->status_code, "200 OK");
  const auto original_cookies = cookies_from(*login_res);

  auto change = client->request("POST", "/api/auth/password",
    json { { "current_password", "route-password" }, { "new_password", "new-route-password" } }.dump(),
    { { "Content-Type", "application/json" },
      { "Cookie", cookie_header(original_cookies) },
      { "X-CSRF-Token", original_cookies.csrf } });
  ASSERT_EQ(change->status_code, "200 OK");

  // OWASP ASVS 4.0.3 V3.4.1 requires rotating the session token on password change
  const auto new_cookies = cookies_from(*change);
  EXPECT_FALSE(new_cookies.session.empty());
  EXPECT_NE(new_cookies.session, original_cookies.session);

  // The old session token must be revoked
  auto old_session_check = client->request("GET", "/api/auth/session", "", { { "Cookie", cookie_header(original_cookies) } });
  EXPECT_EQ(json::parse(old_session_check->content.string())["authenticated"], false);
}

TEST_F(SessionAuthRoutes, RevokeAllAcceptsLegacyCaseAndRequiresOneExplicitFlag) {
  auto client = connect();
  const auto response = login(*client, "route-user", "route-password");
  ASSERT_EQ(response->status_code, "200 OK");
  const auto cookies = cookies_from(*response);
  const web::CaseInsensitiveMultimap headers {
    { "Cookie", cookie_header(cookies) }, { "X-CSRF-Token", cookies.csrf }
  };
  for (const auto *query : { "", "?all=0", "?all=0&ALL=1" }) {
    EXPECT_EQ(client->request("DELETE", std::string("/api/auth/sessions") + query, "", headers)->status_code, "400 Bad Request");
  }
  const auto revoked = client->request("DELETE", "/api/auth/sessions?ALL=1", "", headers);
  ASSERT_EQ(revoked->status_code, "200 OK");
  EXPECT_EQ(json::parse(revoked->content.string())["revoked"], 1);
  EXPECT_NE(cookie_line(*revoked, cookie_name("session")).find("Max-Age=0"), std::string::npos);
  EXPECT_EQ(client->request("GET", "/api/auth/sessions", "", headers)->status_code, "401 Unauthorized");
}

TEST_F(SessionAuthRoutes, CookieAuthenticatedStateChangeRequiresCsrfHeader) {
  auto client = connect();
  const auto response = login(*client, "route-user", "route-password");
  ASSERT_EQ(response->status_code, "200 OK");
  const auto cookies = cookies_from(*response);

  const auto missing = client->request("POST", "/api/auth/logout", "", { { "Cookie", cookie_header(cookies) } });
  EXPECT_EQ(missing->status_code, "403 Forbidden");

  const auto wrong = client->request("POST", "/api/auth/logout", "",
    { { "Cookie", cookie_header(cookies) }, { "X-CSRF-Token", std::string(64, 'a') } });
  EXPECT_EQ(wrong->status_code, "403 Forbidden");

  const auto accepted = client->request("POST", "/api/auth/logout", "",
    { { "Cookie", cookie_header(cookies) }, { "X-CSRF-Token", cookies.csrf } });
  EXPECT_EQ(accepted->status_code, "200 OK");

  const auto listed = client->request("GET", "/api/auth/sessions", "", { { "Cookie", cookie_header(cookies) } });
  EXPECT_EQ(listed->status_code, "401 Unauthorized");
}

TEST_F(SessionAuthRoutes, InFlightWriteAfterARotationKeepsItsCsrfVerifier) {
  // A write that left the browser just before a rotation carries both the
  // previous cookie and the previous CSRF token; the grace window must honor
  // both, otherwise writes start failing while the page still authenticates.
  auto client = connect();
  const auto response = login(*client, "route-user", "route-password", true);
  ASSERT_EQ(response->status_code, "200 OK");
  const auto cookies = cookies_from(*response);

  const auto session = client->request("GET", "/api/auth/session", "", { { "Cookie", cookie_header(cookies) } });
  ASSERT_EQ(session->status_code, "200 OK");

  const auto rejected = client->request("POST", "/api/auth/logout", "",
    { { "Cookie", cookie_header(cookies) }, { "X-CSRF-Token", std::string(64, 'b') } });
  EXPECT_EQ(rejected->status_code, "403 Forbidden");

  const auto accepted = client->request("POST", "/api/auth/logout", "",
    { { "Cookie", cookie_header(cookies) }, { "X-CSRF-Token", cookies.csrf } });
  EXPECT_EQ(accepted->status_code, "200 OK") << accepted->content.string();
}

TEST_F(SessionAuthRoutes, FiveFailuresThenRateLimit) {
  auto client = connect();
  for (int attempt = 0; attempt != 5; ++attempt) {
    EXPECT_EQ(login(*client, "rate-limited-user", "wrong-password")->status_code, "401 Unauthorized");
  }
  const auto limited = login(*client, "rate-limited-user", "wrong-password");
  EXPECT_EQ(limited->status_code, "429 Too Many Requests");
  ASSERT_NE(limited->header.find("Retry-After"), limited->header.end());
  EXPECT_GT(std::stoi(limited->header.find("Retry-After")->second), 0);
}

TEST_F(SessionAuthRoutes, LoginRejectsCrossSiteBrowserRequests) {
  auto client = connect();
  const auto response = client->request("POST", "/api/auth/login",
    json { { "username", "route-user" }, { "password", "route-password" } }.dump(),
    { { "Content-Type", "application/json" }, { "Origin", "https://evil.example" } });
  EXPECT_EQ(response->status_code, "403 Forbidden");
}

TEST_F(SessionAuthRoutes, SessionListMasksAddressAndMarksCurrent) {
  auto client = connect();
  const auto first = login(*client, "route-user", "route-password");
  const auto second = login(*client, "route-user", "route-password");
  ASSERT_EQ(first->status_code, "200 OK");
  ASSERT_EQ(second->status_code, "200 OK");
  const auto cookies = cookies_from(*first);

  const auto listed = client->request("GET", "/api/auth/sessions", "", { { "Cookie", cookie_header(cookies) } });
  ASSERT_EQ(listed->status_code, "200 OK");
  const auto body = json::parse(listed->content.string());
  ASSERT_EQ(body["sessions"].size(), 2u);
  EXPECT_EQ(body["current"], json::parse(first->content.string())["session_id"]);
  for (const auto &session : body["sessions"]) {
    EXPECT_EQ(session["client_ip"], "127.0.0.x");
    EXPECT_LE(session["user_agent"].get<std::string>().size(), 99u);
  }
}
