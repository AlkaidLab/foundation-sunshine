/**
 * @file src/file_mapping_ws_session.cpp
 * @brief Boost.Beast WebSocket session wrapper for file mapping.
 */
#include "file_mapping_ws_session.h"

#include <algorithm>
#include <utility>
#include <vector>

#include <boost/asio/buffer.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <nlohmann/json.hpp>

#include "src/logging.h"

#include "file_mapping_rpc.h"

namespace file_mapping_ws {
  namespace {
    outbound_frame_t
    make_session_error_frame(std::string message) {
      outbound_frame_t out;
      out.kind = frame_kind_e::text;
      out.text = file_mapping::rpc::make_error(0, "session_error", std::move(message)).dump();
      return out;
    }
  }  // namespace

  beast_session_t::beast_session_t(
    websocket_stream_t stream,
    session_token_validator_t validate_token,
    client_uuid_authorizer_t authorize_peer_uuid,
    session_core_t core,
    std::string expected_path,
    file_mapping::operations::execution_context_t operations_context,
    transport_config_t config,
    std::function<void()> on_close):
      ws_(std::move(stream)),
      authentication_timer_(ws_.get_executor()),
      validate_token_(std::move(validate_token)),
      authorize_peer_uuid_(std::move(authorize_peer_uuid)),
      core_(std::move(core)),
      expected_path_(std::move(expected_path)),
      operations_context_(std::move(operations_context)),
      config_(std::move(config)),
      on_close_(std::move(on_close)) {
  }

  beast_session_t::~beast_session_t() {
    if (on_close_) {
      on_close_();
    }
  }

  bool
  beast_session_t::authorization_expired() const {
    return config_.authorization_for_client && authorization_.expired();
  }

  void
  beast_session_t::watch_revocation() {
    revocation_timer_.expires_after(std::chrono::seconds(1));
    revocation_timer_.async_wait([weak = weak_from_this()](beast::error_code ec) {
      const auto self = weak.lock();
      if (ec || !self || self->socket_closed_) return;
      if (self->authorization_expired()) {
        self->close_with_error("file mapping client authorization revoked");
      }
      else {
        self->watch_revocation();
      }
    });
  }

  void
  beast_session_t::start() {
    authentication_timer_.expires_after(config_.authentication_timeout);
    authentication_timer_.async_wait([self = shared_from_this()](beast::error_code ec) {
      // A completion already queued before cancel() can still report success.
      if (!ec && self->core_.state() == session_state_e::awaiting_hello) {
        self->close_with_error("file mapping authentication timed out");
      }
    });
    ws_.read_message_max(std::max<std::uint64_t>(config_.max_control_frame_bytes, config_.max_binary_frame_bytes));
    ws_.next_layer().async_handshake(ssl::stream_base::server,
      [self = shared_from_this()](beast::error_code ec) {
        self->on_tls_handshake(ec);
      });
  }

  void
  beast_session_t::close() {
    close_requested_ = true;
    if (!write_active_) {
      close_with_error();
    }
  }

  void
  beast_session_t::on_tls_handshake(beast::error_code ec) {
    if (ec) {
      close_with_error("TLS handshake failed: " + ec.message());
      return;
    }

    upgrade_request_.header_limit(16 * 1024);
    upgrade_request_.body_limit(0);
    http::async_read_header(ws_.next_layer(), read_buffer_, upgrade_request_,
      [self = shared_from_this()](beast::error_code read_ec, std::size_t bytes_transferred) {
        self->on_ws_request(read_ec, bytes_transferred);
      });
  }

  void
  beast_session_t::on_ws_request(beast::error_code ec, std::size_t /*bytes_transferred*/) {
    if (ec) {
      close_with_error("WebSocket upgrade request read failed: " + ec.message());
      return;
    }
    const auto &request = upgrade_request_.get();
    if (!upgrade_request_.is_done() || !websocket::is_upgrade(request)) {
      close_with_error("Invalid WebSocket upgrade request");
      return;
    }

    const auto target_result = validate_session_target(
      request.target(),
      expected_path_,
      validate_token_);
    if (!target_result.ok) {
      close_with_error("WebSocket session target rejected: " + target_result.error);
      return;
    }

    if (config_.authorization_for_client) {
      authorization_ = config_.authorization_for_client(target_result.client_uuid);
      if (authorization_.expired()) {
        close_with_error("file mapping client authorization revoked");
        return;
      }
      watch_revocation();
    }
    core_ = session_core_t { "host", target_result.client_uuid, authorize_peer_uuid_, operations_context_ };
    ws_.async_accept(request, [self = shared_from_this()](beast::error_code accept_ec) {
      self->on_ws_accept(accept_ec);
    });
  }

  void
  beast_session_t::on_ws_accept(beast::error_code ec) {
    if (ec) {
      close_with_error("WebSocket accept failed: " + ec.message());
      return;
    }

    read_next();
  }

  void
  beast_session_t::read_next() {
    if (close_requested_) {
      close_with_error("WebSocket close requested before next read");
      return;
    }

    ws_.async_read(read_buffer_,
      [self = shared_from_this()](beast::error_code ec, std::size_t bytes_transferred) {
        self->on_read(ec, bytes_transferred);
      });
  }

  void
  beast_session_t::on_read(beast::error_code ec, std::size_t /*bytes_transferred*/) {
    if (authorization_expired()) {
      close_with_error("file mapping client authorization revoked");
      return;
    }
    if (ec == websocket::error::closed) {
      close_with_error();
      return;
    }
    if (ec) {
      close_with_error("WebSocket read failed: " + ec.message());
      return;
    }

    const auto authenticating = core_.state() == session_state_e::awaiting_hello;
    inbound_result_t result;
    if (ws_.got_text()) {
      if (read_buffer_.size() > config_.max_control_frame_bytes) {
        close_with_error("WebSocket text frame exceeds configured size limit");
        return;
      }
      result = core_.handle_text(beast::buffers_to_string(read_buffer_.data()), authentication_timer_.expiry());
    }
    else {
      if (read_buffer_.size() > config_.max_binary_frame_bytes) {
        close_with_error("WebSocket binary frame exceeds configured size limit");
        return;
      }
      std::vector<std::uint8_t> bytes(read_buffer_.size());
      boost::asio::buffer_copy(boost::asio::buffer(bytes), read_buffer_.data());
      result = core_.handle_binary(bytes.data(), bytes.size());
    }
    read_buffer_.consume(read_buffer_.size());
    if (authenticating && core_.state() == session_state_e::ready) {
      authentication_timer_.cancel();
    }

    if (!result.ok && !result.reply && !result.error.empty()) {
      BOOST_LOG(warning) << "File mapping WebSocket session rejected message: " << result.error;
      queue_reply(make_session_error_frame(result.error));
    }
    else if (result.reply) {
      queue_reply(std::move(*result.reply));
    }

    if (!result.ok || result.close) {
      close_requested_ = true;
      pending_close_reason_ = result.error.empty() ? "WebSocket session closed after protocol error" : result.error;
      if (!write_active_) {
        close_with_error(pending_close_reason_);
      }
      return;
    }

    read_next();
  }

  void
  beast_session_t::queue_reply(outbound_frame_t frame) {
    if (write_queue_.size() >= config_.max_write_queue_frames) {
      close_requested_ = true;
      close_with_error("WebSocket write queue limit exceeded");
      return;
    }

    write_queue_.emplace_back(std::move(frame));
    if (!write_active_) {
      write_next();
    }
  }

  void
  beast_session_t::write_next() {
    if (authorization_expired()) {
      close_with_error("file mapping client authorization revoked");
      return;
    }
    if (write_queue_.empty()) {
      write_active_ = false;
      if (close_requested_) {
        close_with_error(pending_close_reason_.empty() ? "WebSocket close requested after queued writes" : pending_close_reason_);
      }
      return;
    }

    write_active_ = true;
    auto &front = write_queue_.front();
    ws_.text(front.kind == frame_kind_e::text);
    if (front.kind == frame_kind_e::text) {
      ws_.async_write(boost::asio::buffer(front.text),
        [self = shared_from_this()](beast::error_code ec, std::size_t bytes_transferred) {
          self->on_write(ec, bytes_transferred);
        });
    }
    else {
      ws_.async_write(boost::asio::buffer(front.binary),
        [self = shared_from_this()](beast::error_code ec, std::size_t bytes_transferred) {
          self->on_write(ec, bytes_transferred);
        });
    }
  }

  void
  beast_session_t::on_write(beast::error_code ec, std::size_t /*bytes_transferred*/) {
    if (ec) {
      close_with_error("WebSocket write failed: " + ec.message());
      return;
    }

    write_queue_.pop_front();
    write_next();
  }

  void
  beast_session_t::close_with_error(const std::string &reason) {
    if (socket_closed_) {
      return;
    }

    if (!reason.empty()) {
      BOOST_LOG(warning) << "Closing file mapping WebSocket session: " << reason;
    }

    close_requested_ = true;
    socket_closed_ = true;
    authentication_timer_.cancel();
    beast::error_code ignored;
    ws_.next_layer().next_layer().shutdown(tcp::socket::shutdown_both, ignored);
    ws_.next_layer().next_layer().close(ignored);
  }
}  // namespace file_mapping_ws
