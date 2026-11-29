/**
 * @file src/file_mapping/service.cpp
 * @brief Built-in feature service for Windows directory mapping.
 */
#include "service.h"

#include <thread>
#include <utility>

#include "src/logging.h"

#include "file_mapping_config.h"
#include "file_mapping_operations.h"
#include "file_mapping_store.h"

using namespace std::literals;

namespace file_mapping {
  struct service_t::listener_t {
    boost::asio::io_context io;
    std::shared_ptr<file_mapping_ws::server_t> server;
    std::shared_ptr<file_mapping_token::token_store_t> tokens;
    std::thread thread;
    std::uint16_t port = 0;

    ~listener_t() {
      io.stop();
      if (thread.joinable()) thread.join();
      if (server) server->stop();
    }
  };

  service_t::service_t() = default;

  service_t::~service_t() {
    stop();
  }

  void
  service_t::start(config_t config) {
    std::lock_guard lock { mutex_ };
    listener_.reset();
    start_error_.clear();

    config_ = std::move(config);
    if (config_.bind_address.empty()) {
      config_.bind_address = "0.0.0.0";
    }

    auto config_result = file_mapping_config::parse_mappings_json(config_.mappings_json);
    for (const auto &config_warning : config_result.warnings) {
      BOOST_LOG(warning) << config_warning;
    }
    file_mapping_store::global().replace(std::move(config_result.mappings));
    configured_ = true;
    refresh_listener_locked();
  }

  void
  service_t::refresh_listener() {
    std::lock_guard lock { mutex_ };
    if (configured_) refresh_listener_locked();
  }

  void
  service_t::refresh_listener_locked() {
    if (file_mapping_store::global().snapshot().empty()) {
      listener_.reset();
      start_error_.clear();
      return;
    }
    if (listener_ && listener_->server->state() == file_mapping_ws::transport_state_e::listening) return;
    listener_.reset();

    auto operations_context = file_mapping::operations::execution_context_t {};
    operations_context.mapping_provider = []() {
      return file_mapping_store::global().snapshot();
    };

    auto token_store = std::make_shared<file_mapping_token::token_store_t>();
    file_mapping_ws::transport_config_t transport_config;
    transport_config.bind_address = config_.bind_address;
    transport_config.port = config_.port;
    transport_config.certificate_file = config_.certificate_file;
    transport_config.private_key_file = config_.private_key_file;
    // The capability endpoint is served by nvhttp HTTPS after paired-client
    // certificate verification. The Beast data port is additionally gated by
    // a short-lived token bound to the certificate-derived client UUID.
    transport_config.require_client_certificate = false;

    auto candidate = std::make_unique<listener_t>();
    candidate->server = std::make_shared<file_mapping_ws::server_t>(
      candidate->io,
      std::move(transport_config),
      [token_store](std::string_view token) {
        return token_store->consume(std::string { token });
      },
      config_.authorize_client,
      operations_context);

    if (auto result = candidate->server->start(); !result.ok) {
      start_error_ = result.error;
      BOOST_LOG(warning) << "File mapping WebSocket server disabled: "sv << result.error;
      return;
    }
    candidate->port = candidate->server->bound_port();
    candidate->tokens = std::move(token_store);
    candidate->thread = std::thread([active = candidate.get()] {
      try {
        active->io.run();
      }
      catch (const std::exception &err) {
        BOOST_LOG(error) << "File mapping WebSocket server failed: "sv << err.what();
        active->server->stop();
      }
    });
    BOOST_LOG(info) << "File mapping WebSocket server listening on port ["sv << candidate->port << "]"sv;
    listener_ = std::move(candidate);
    start_error_.clear();
  }

  void
  service_t::stop() {
    std::lock_guard lock { mutex_ };
    configured_ = false;
    listener_.reset();
    start_error_.clear();
  }

  file_mapping_http::http_response_t
  service_t::make_capability_response(std::string client_uuid, std::string_view request_host) {
    return file_mapping_http::make_capability_response(make_capability_state(std::move(client_uuid)), request_host);
  }

  file_mapping_http::capability_state_t
  service_t::make_capability_state(std::string client_uuid) {
    std::lock_guard lock { mutex_ };
    file_mapping_http::capability_state_t state;
    state.enabled = configured_ && !file_mapping_store::global().snapshot().empty();
    state.session_endpoint = "/api/v1/file-mapping/session";
    state.client_uuid = std::move(client_uuid);
    state.diagnostics["bind_address"] = config_.bind_address.empty() ? "0.0.0.0" : config_.bind_address;
    state.diagnostics["configured_port"] = std::to_string(config_.port);

    state.error = start_error_;
    if (!start_error_.empty()) {
      state.diagnostics["start_error"] = start_error_;
    }
    if (state.enabled && listener_ && listener_->server->state() == file_mapping_ws::transport_state_e::listening) {
      state.listening = true;
      state.port = listener_->port;
    }

    state.diagnostics["listening"] = state.listening ? "true" : "false";
    state.diagnostics["bound_port"] = std::to_string(state.port);
    state.diagnostics["client_certificate"] = state.client_uuid.empty() ? "missing" : "verified";

    if (state.client_uuid.empty()) {
      state.error = "paired client certificate is required for file mapping";
      state.diagnostics["token"] = "not_issued";
    }
    else if (config_.authorize_client && !config_.authorize_client(state.client_uuid)) {
      state.error = "paired client is not authorized for file mapping";
      state.diagnostics["token"] = "not_issued";
      state.diagnostics["client_authorized"] = "false";
    }
    else if (state.listening && state.port != 0) {
      state.diagnostics["client_authorized"] = config_.authorize_client ? "true" : "not_configured";
      state.session_token = listener_->tokens->issue(state.client_uuid);
      state.diagnostics["token"] = state.session_token.empty() ? "rate_limited" : "issued";
      if (state.session_token.empty() && state.error.empty()) {
        state.error = "file mapping session token rate limited";
      }
    }
    else {
      state.diagnostics["token"] = "not_issued";
    }

    return state;
  }

  service_t &
  host_service() {
    static service_t service;
    return service;
  }
}  // namespace file_mapping
