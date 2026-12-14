/**
 * @file src/confighttp.cpp
 * @brief Web UI HTTPS listener lifecycle and module shutdown.
 */
#include "confighttp.h"
#include "confighttp/qq_mail.h"
#include "httpcommon.h"
#include "nvhttp.h"
#include <boost/asio.hpp>
#include "ai/http_stream.h"
#include "config.h"
#include "confighttp/local_auth_token.h"
#include "confighttp/routes.h"
#include "confighttp/types.h"
#include "globals.h"
#include "image_enhancement/api.h"
#include "file_handler.h"
#include "logging.h"
#include "network.h"
#include "sparxie/runtime.h"
#include "src/confighttp/web_install.h"
#include <atomic>
#include <latch>
#include <optional>
#include <thread>

using namespace std::literals;

namespace confighttp {
  void
  start() {
    auto shutdown_event = mail::man->event<bool>(mail::shutdown);

    // An update that was stopped between moving the Web UI folder aside and finishing leaves the
    // old folder beside the live one; use it when the live one is not complete.
    if (confighttp::web_install::recover_previous(file_handler::path_from_utf8(WEB_DIR))) {
      BOOST_LOG(warning) << "The Web UI folder was missing; the one an interrupted update left aside was put back"sv;
    }
    else if (!confighttp::web_install::is_complete(file_handler::path_from_utf8(WEB_DIR))) {
      BOOST_LOG(error) << "The Web UI folder is missing or incomplete: this installation needs a repair (run the installer again)"sv;
    }

    if (!local_auth_token::initialize()) {
      BOOST_LOG(error) << "Local Web UI credential initialization failed; local API requests will require another credential";
    }
    local_auth_token::start_monitor();  // Also retry a transient Windows startup failure.

    auto port_https = net::map_port(PORT_HTTPS);
    auto address_family = net::af_from_enum_string(config::sunshine.address_family);

    https_server_t server { config::nvhttp.cert, config::nvhttp.pkey };
    register_routes(server);
    ::sparxie::note_host_started();
    server.config.reuse_address = true;
    server.config.address = net::get_bind_address(address_family);
    server.config.port = port_https;
    // A health check asks for several groups at once, and each handler blocks until
    // that group's probe budget. Two threads let one encoder probe stall every other
    // page. Eight keeps a slow probe from taking the whole UI without a large pool.
    server.config.thread_pool_size = 8;
    // Enforce the limit while Beast is parsing and buffering the request, before
    // individual handlers parse it. This still leaves headroom for the 10 MiB
    // base64 cover-upload endpoint.
    server.config.max_request_streambuf_size = 16 * 1024 * 1024;

    // A concrete bind address intentionally limits remote Sunshine traffic to
    // one interface. Keep an IPv4 loopback-only Web UI listener so the local
    // GUI/tray and Control Panel entry points remain available. The Panel
    // intentionally uses 127.0.0.1, including when the configured address is
    // IPv6.
    std::optional<https_server_t> loopback_server;
    if (!config::sunshine.bind_address.empty()) {
      boost::system::error_code bind_error;
      const auto configured_address = boost::asio::ip::make_address(config::sunshine.bind_address, bind_error);
      if (!bind_error && (configured_address.is_v6() || !configured_address.is_unspecified())) {
        const bool already_uses_panel_loopback = configured_address.is_v4() &&
                                                 configured_address.to_v4() == boost::asio::ip::address_v4::loopback();
        if (!already_uses_panel_loopback) {
          loopback_server.emplace(config::nvhttp.cert, config::nvhttp.pkey);
          loopback_server->default_resource = server.default_resource;
          loopback_server->resource = server.resource;
          loopback_server->config.reuse_address = true;
          loopback_server->config.address = "127.0.0.1";
          loopback_server->config.port = port_https;
          loopback_server->config.thread_pool_size = server.config.thread_pool_size;
          loopback_server->config.max_request_streambuf_size = server.config.max_request_streambuf_size;
        }
      }
    }

    auto accept_and_run = [&](https_server_t *server,
                            const char *listener_name,
                            std::string listener_address,
                            bool required,
                            const std::shared_ptr<std::latch> &startup_latch,
                            const std::shared_ptr<std::atomic_bool> &startup_signaled) {
      const auto signal_startup = [&]() {
        if (startup_latch && startup_signaled && !startup_signaled->exchange(true)) {
          startup_latch->count_down();
        }
      };
      try {
        server->start([listener_name,
                        listener_address = std::move(listener_address),
                        startup_latch,
                        startup_signaled](unsigned short port) {
          if (startup_latch && startup_signaled && !startup_signaled->exchange(true)) {
            startup_latch->count_down();
          }
          BOOST_LOG(debug) << "Configuration UI listener ["sv << listener_name << "] ready at [https://"
                           << listener_address << ':' << port << "]"sv;
        });
        // start() also returns, without a ready call, when shutdown stopped the server before it began: whoever waits for the start must not wait on.
        signal_startup();
      }
      catch (boost::system::system_error &err) {
        signal_startup();
        // It's possible the exception gets thrown after calling server->stop() from a different thread
        if (shutdown_event->peek()) {
          return;
        }
        if (!required) {
          BOOST_LOG(warning) << "Optional Configuration UI listener ["sv << listener_name
                             << "] could not start on ["sv << listener_address << ':' << port_https
                             << "]: "sv << err.what();
          return;
        }
        BOOST_LOG(fatal) << "Couldn't start Configuration HTTPS server on port ["sv << port_https << "]: "sv << err.what();
        shutdown_event->raise(true);
        return;
      }
      catch (std::exception &err) {
        signal_startup();
        if (shutdown_event->peek()) {
          return;
        }
        if (!required) {
          BOOST_LOG(warning) << "Optional Configuration UI listener ["sv << listener_name
                             << "] failed on ["sv << listener_address << ':' << port_https
                             << "]: "sv << err.what();
          return;
        }
        BOOST_LOG(fatal) << "Configuration HTTPS server failed to start: "sv << err.what();
        shutdown_event->raise(true);
        return;
      }
    };
    const auto listener_host = [](const std::string &address) {
      boost::system::error_code error;
      const auto parsed = boost::asio::ip::make_address(address, error);
      return error ? address : net::addr_to_url_escaped_string(parsed);
    };

    std::thread tcp {
      accept_and_run,
      &server,
      "configured",
      listener_host(server.config.address),
      true,
      nullptr,
      nullptr
    };
    std::thread loopback_tcp;
    std::shared_ptr<std::latch> loopback_startup_latch;
    std::shared_ptr<std::atomic_bool> loopback_startup_signaled;
    if (loopback_server) {
      loopback_startup_latch = std::make_shared<std::latch>(1);
      loopback_startup_signaled = std::make_shared<std::atomic_bool>(false);
      loopback_tcp = std::thread {
        accept_and_run,
        &*loopback_server,
        "loopback",
        listener_host(loopback_server->config.address),
        false,
        loopback_startup_latch,
        loopback_startup_signaled
      };
      loopback_startup_latch->wait();
    }

    // Wait for any event
    std::jthread mailbox_worker([](std::stop_token stop) {
      qq_mail::listen_mailbox(stop, net::map_port(nvhttp::PORT_HTTP), http::unique_id, []() -> std::string {
        using boost::asio::ip::udp;
        boost::asio::io_context io;
        boost::system::error_code ec;
        udp::socket socket(io);
        socket.open(udp::v6(),ec);
        if (ec) return {};
        socket.connect({boost::asio::ip::make_address_v6("2001:4860:4860::8888"),53},ec);
        if (ec) return {};
        const auto local=socket.local_endpoint(ec);
        if (ec || !local.address().is_v6() || (local.address().to_v6().to_bytes()[0] & 0xe0)!=0x20) return {};
        return local.address().to_string();
      });
    });
    shutdown_event->view();
    mailbox_worker.request_stop();

    local_auth_token::stop_monitor();
    ai::http::shutdown_streams();
    image_enhancement::api::shutdown();
    ::sparxie::stop_art_refresh();
    server.stop();
    if (loopback_server) {
      loopback_server->stop();
    }

    tcp.join();
    if (loopback_tcp.joinable()) {
      loopback_tcp.join();
    }
  }
}  // namespace confighttp
