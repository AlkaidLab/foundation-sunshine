/**
 * @file src/rtsp.cpp
 * @brief Definitions for RTSP streaming.
 */
#define BOOST_BIND_GLOBAL_PLACEHOLDERS

// Limelight-internal.h includes C11 atomics. Pre-include the header outside
// the C-linkage block so libstdc++ does not parse its C++ templates as C.
#include <stdatomic.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <moonlight-common-c/src/Limelight-internal.h>
#include <moonlight-common-c/src/RtpCcfb.h>
#include <moonlight-common-c/src/Rtsp.h>
}

// standard includes
#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstring>
#include <limits>
#include <optional>
#include <set>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

// lib includes
#include <boost/algorithm/string/predicate.hpp>
#include <boost/asio.hpp>
#include <boost/atomic.hpp>
#include <boost/bind.hpp>

// local includes
#include "clipboard_bridge.h"
#include "config.h"
#include "cursor_channel.h"
#include "ds5/control_extension.h"
#include "entry_handler.h"
#include "globals.h"
#include "hdr/dynamic_hdr_selection.h"
#include "input.h"
#include "logging.h"
#include "network.h"
#include "remote_connect/observations.h"
#include "remote_connect/service.h"
#include "telemetry/telemetry.h"
#include "nvhttp.h"
#include "pyrowave/packet.h"
#include "pyrowave/runtime.h"
#include "display_device/session.h"
#include "process.h"
#include "rtsp.h"
#include "spatial_transport/mat_live_session.h"
#include "src/log_text.h"
#include "stream.h"
#ifdef _WIN32
  #include "usb_stream_tunnel.h"
#endif
#include "streaming/client_framerate.h"
#include "streaming/expected_failures.h"
#include "streaming/fec.h"
#include "sync.h"
#include "text_context/bridge.h"
#include "video.h"

namespace asio = boost::asio;

using asio::ip::tcp;
using asio::ip::udp;

using namespace std::literals;

namespace rtsp_stream {
  namespace {
    boost::atomic_uint32_t launch_preparations { 0 };
    boost::atomic_uint32_t joining_sessions { 0 };

    // clear() removes the sessions from the table before it joins them, so the table can be empty
    // while the display decision of their join is still pending. A deferred restore waits for this
    // count instead of mistaking that window for an idle host.
    struct joining_sessions_guard_t {
      joining_sessions_guard_t() {
        ++joining_sessions;
      }

      ~joining_sessions_guard_t() {
        --joining_sessions;
      }

      joining_sessions_guard_t(const joining_sessions_guard_t &) = delete;
      joining_sessions_guard_t &
      operator=(const joining_sessions_guard_t &) = delete;
    };
  }  // namespace

  // restore_state_impl() holds the session mutex while it waits on the display driver, so the
  // RTSP loop must not run it. The task pool is joined before exit, so the restore cannot outlive
  // the display session. The deferred check and the restore stay under the session mutex.
  void
  restore_deferred_display_state_async() noexcept try {
    if (!display_device::session_t::get().has_deferred_restore()) return;
    task_pool.push([]() {
      try {
        display_device::session_t::get().restore_state_if_deferred();
      }
      catch (const std::exception &e) {
        BOOST_LOG(error) << "Failed to restore deferred display state: "sv << e.what();
      }
      catch (...) {
        BOOST_LOG(error) << "Failed to restore deferred display state"sv;
      }
    });
  }
  catch (...) {
    BOOST_LOG(error) << "Failed to schedule deferred display restore"sv;
  }

  launch_preparation_guard_t::launch_preparation_guard_t() noexcept {
    ++launch_preparations;
  }

  launch_preparation_guard_t::~launch_preparation_guard_t() noexcept {
    if (--launch_preparations == 0) restore_deferred_display_state_async();
  }

  void
  launch_session_t::set_hdr_target(
    const hdr::client_display_capabilities_t &capabilities,
    hdr::target_source_e source) {
    hdr_capabilities = capabilities;
    hdr_target_source = source;
    sync_hdr_environment();
  }

  void
  launch_session_t::sync_hdr_environment() {
    env["SUNSHINE_CLIENT_HDR_BRIGHTNESS_REPORTED"] = reported_hdr_capabilities.reported ? "true" : "false";
    env["SUNSHINE_CLIENT_HDR_BRIGHTNESS_SOURCE"] = std::string { hdr::to_string(hdr_target_source) };
    env["SUNSHINE_CLIENT_HDR_MAX_NITS"] = std::to_string(hdr_capabilities.max_nits);
    env["SUNSHINE_CLIENT_HDR_MIN_NITS"] = std::to_string(hdr_capabilities.min_nits);
    env["SUNSHINE_CLIENT_HDR_MAX_FULL_FRAME_NITS"] = std::to_string(hdr_capabilities.max_full_frame_nits);
  }

  namespace {
    bool
    parse_legacy_surround_params(std::string_view params, int requested_channels, audio::stream_params_t &result) {
      if (params.length() <= 3 || !std::all_of(params.begin(), params.end(), [](char c) { return std::isdigit((unsigned char) c); })) {
        return false;
      }

      int channel_count = params[0] - '0';
      int streams = params[1] - '0';
      int coupled_streams = params[2] - '0';
      if (channel_count != requested_channels || channel_count < 2 || channel_count > platf::speaker::MAX_SPEAKERS ||
          streams + coupled_streams != channel_count || params.length() != (size_t) channel_count + 3) {
        return false;
      }

      for (int i = 0; i < channel_count; ++i) {
        auto map_value = params[i + 3] - '0';
        if (map_value < 0 || map_value >= channel_count) {
          return false;
        }

        result.mapping[i] = (std::uint8_t) map_value;
      }

      result.channelCount = channel_count;
      result.streams = streams;
      result.coupledStreams = coupled_streams;
      return true;
    }

    bool
    parse_delimited_surround_params(std::string_view params, int requested_channels, audio::stream_params_t &result) {
      std::vector<int> values;
      values.reserve(3 + platf::speaker::MAX_SPEAKERS);

      int current = 0;
      bool has_digit = false;
      for (char ch : params) {
        if (std::isdigit((unsigned char) ch)) {
          current = current * 10 + (ch - '0');
          has_digit = true;
          continue;
        }

        if (ch == ',' || ch == ';' || ch == ':' || ch == '|' || std::isspace((unsigned char) ch)) {
          if (has_digit) {
            values.push_back(current);
            current = 0;
            has_digit = false;
          }
          continue;
        }

        return false;
      }

      if (has_digit) {
        values.push_back(current);
      }

      if (values.size() < 3) {
        return false;
      }

      int channel_count = values[0];
      int streams = values[1];
      int coupled_streams = values[2];

      if (channel_count != requested_channels || channel_count < 2 || channel_count > platf::speaker::MAX_SPEAKERS ||
          streams + coupled_streams != channel_count || values.size() != (size_t) channel_count + 3) {
        return false;
      }

      for (int i = 0; i < channel_count; ++i) {
        auto map_value = values[i + 3];
        if (map_value < 0 || map_value >= channel_count) {
          return false;
        }

        result.mapping[i] = (std::uint8_t) map_value;
      }

      result.channelCount = channel_count;
      result.streams = streams;
      result.coupledStreams = coupled_streams;
      return true;
    }

    bool
    parse_surround_params(std::string_view params, int requested_channels, audio::stream_params_t &result) {
      return parse_legacy_surround_params(params, requested_channels, result) ||
             parse_delimited_surround_params(params, requested_channels, result);
    }
  }  // namespace

  void
  free_msg(PRTSP_MESSAGE msg) {
    freeMessage(msg);

    delete msg;
  }

#pragma pack(push, 1)

  struct encrypted_rtsp_header_t {
    // We set the MSB in encrypted RTSP messages to allow format-agnostic
    // parsing code to be able to tell encrypted from plaintext messages.
    static constexpr std::uint32_t ENCRYPTED_MESSAGE_TYPE_BIT = 0x80000000;

    uint8_t *
    payload() {
      return (uint8_t *) (this + 1);
    }

    std::uint32_t
    payload_length() {
      return util::endian::big<std::uint32_t>(typeAndLength) & ~ENCRYPTED_MESSAGE_TYPE_BIT;
    }

    bool
    is_encrypted() {
      return !!(util::endian::big<std::uint32_t>(typeAndLength) & ENCRYPTED_MESSAGE_TYPE_BIT);
    }

    // This field is the length of the payload + ENCRYPTED_MESSAGE_TYPE_BIT in big-endian
    std::uint32_t typeAndLength;

    // This field is the number used to initialize the bottom 4 bytes of the AES IV in big-endian
    std::uint32_t sequenceNumber;

    // This field is the AES GCM authentication tag
    std::uint8_t tag[16];
  };

#pragma pack(pop)

  class rtsp_server_t;

  using msg_t = util::safe_ptr<RTSP_MESSAGE, free_msg>;
  using cmd_func_t = std::function<void(rtsp_server_t *server, tcp::socket &, launch_session_t &, msg_t &&)>;

  void
  print_msg(PRTSP_MESSAGE msg);
  void
  cmd_not_found(tcp::socket &sock, launch_session_t &, msg_t &&req);
  void
  respond(tcp::socket &sock, launch_session_t &session, POPTION_ITEM options, int statuscode, const char *status_msg, int seqn, const std::string_view &payload);

  class socket_t: public std::enable_shared_from_this<socket_t> {
  public:
    using claim_plaintext_fn_t = std::function<std::shared_ptr<launch_session_t>(std::string_view)>;
    using claim_encrypted_fn_t = std::function<encrypted_launch_claim_t(std::string_view, std::string_view, crypto::aes_t)>;
    using release_claim_fn_t = std::function<void(std::uint32_t)>;

    socket_t(boost::asio::io_context &io_context,
      std::function<void(tcp::socket &sock, launch_session_t &, msg_t &&)> &&handle_data_fn,
      claim_plaintext_fn_t &&claim_plaintext_fn,
      claim_encrypted_fn_t &&claim_encrypted_fn,
      release_claim_fn_t &&release_claim_fn):
        handle_data_fn { std::move(handle_data_fn) },
        claim_plaintext_fn { std::move(claim_plaintext_fn) },
        claim_encrypted_fn { std::move(claim_encrypted_fn) },
        release_claim_fn { std::move(release_claim_fn) },
        sock { io_context },
        handshake_timer { io_context } {
    }

    ~socket_t() {
      if (session && release_claim_fn) {
        release_claim_fn(session->id);
      }
    }

    void
    start(std::string remote, std::chrono::milliseconds timeout) {
      remote_address = std::move(remote);
      handshake_timer.expires_after(timeout);
      handshake_timer.async_wait([socket = shared_from_this()](const boost::system::error_code &ec) {
        if (ec == boost::asio::error::operation_aborted) {
          return;
        }
        BOOST_LOG(debug) << "RTSP initial handshake timeout for peer "sv << socket->remote_address;
        boost::system::error_code close_ec;
        socket->sock.close(close_ec);
      });
      boost::asio::async_read(
        sock,
        boost::asio::buffer(&initial_type_and_length, sizeof(initial_type_and_length)),
        boost::bind(&socket_t::handle_initial_read,
          shared_from_this(),
          boost::asio::placeholders::error,
          boost::asio::placeholders::bytes_transferred));
    }

    static void
    handle_initial_read(std::shared_ptr<socket_t> &socket, const boost::system::error_code &ec, std::size_t bytes) {
      if (ec || bytes < sizeof(socket->initial_type_and_length)) {
        BOOST_LOG(debug) << "RTSP: unable to inspect initial message: "sv << ec.message();
        boost::system::error_code close_ec;
        socket->sock.close(close_ec);
        return;
      }

      const auto initial = util::endian::big<std::uint32_t>(socket->initial_type_and_length);
      if ((initial & encrypted_rtsp_header_t::ENCRYPTED_MESSAGE_TYPE_BIT) != 0) {
        std::memcpy(socket->begin, &socket->initial_type_and_length, sizeof(socket->initial_type_and_length));
        boost::asio::async_read(
          socket->sock,
          boost::asio::buffer(socket->begin + sizeof(socket->initial_type_and_length),
            sizeof(encrypted_rtsp_header_t) - sizeof(socket->initial_type_and_length)),
          boost::bind(&socket_t::handle_initial_encrypted_header_rest,
            socket->shared_from_this(),
            boost::asio::placeholders::error,
            boost::asio::placeholders::bytes_transferred));
        return;
      }

      socket->session = socket->claim_plaintext_fn(socket->remote_address);
      if (!socket->session) {
        BOOST_LOG(debug) << "No unambiguous plaintext RTSP launch ticket for peer "sv << socket->remote_address;
        boost::system::error_code close_ec;
        socket->sock.close(close_ec);
        return;
      }
      std::memcpy(socket->msg_buf.data(), &socket->initial_type_and_length, sizeof(socket->initial_type_and_length));
      socket->begin = socket->msg_buf.data() + sizeof(socket->initial_type_and_length);
      socket->sock.async_read_some(
        boost::asio::buffer(socket->begin, static_cast<std::size_t>(std::end(socket->msg_buf) - socket->begin)),
        boost::bind(&socket_t::handle_read_plaintext,
          socket->shared_from_this(),
          boost::asio::placeholders::error,
          boost::asio::placeholders::bytes_transferred));
    }

    static void
    handle_initial_encrypted_header_rest(std::shared_ptr<socket_t> &socket,
      const boost::system::error_code &ec,
      std::size_t bytes) {
      if (ec || bytes < sizeof(encrypted_rtsp_header_t) - sizeof(socket->initial_type_and_length)) {
        BOOST_LOG(debug) << "RTSP: unable to read initial encrypted header: "sv << ec.message();
        boost::system::error_code close_ec;
        socket->sock.close(close_ec);
        return;
      }
      handle_read_encrypted_header(socket, {}, sizeof(encrypted_rtsp_header_t));
    }

    /**
     * @brief Queue an asynchronous read to begin the next message.
     */
    void
    read() {
      if (begin == std::end(msg_buf) || (session->rtsp_cipher && begin + sizeof(encrypted_rtsp_header_t) >= std::end(msg_buf))) {
        BOOST_LOG(error) << describe_oversized_rtsp_message("read()"sv, remote_address, static_cast<std::uint64_t>(begin - msg_buf.data()), msg_buf.size(), false);

        respond(sock, *session, nullptr, 400, "BAD REQUEST", 0, {});

        boost::system::error_code ec;
        sock.close(ec);
        if (ec) {
          BOOST_LOG(debug) << "Error closing socket: "sv << ec.message();
        }

        return;
      }

      if (session->rtsp_cipher) {
        // For encrypted RTSP, we will read the the entire header first
        boost::asio::async_read(sock, boost::asio::buffer(begin, sizeof(encrypted_rtsp_header_t)), boost::bind(&socket_t::handle_read_encrypted_header, shared_from_this(), boost::asio::placeholders::error, boost::asio::placeholders::bytes_transferred));
      }
      else {
        sock.async_read_some(
          boost::asio::buffer(begin, (std::size_t) (std::end(msg_buf) - begin)),
          boost::bind(
            &socket_t::handle_read_plaintext,
            shared_from_this(),
            boost::asio::placeholders::error,
            boost::asio::placeholders::bytes_transferred));
      }
    }

    /**
     * @brief Handle the initial read of the header of an encrypted message.
     * @param socket The socket the message was received on.
     * @param ec The error code of the read operation.
     * @param bytes The number of bytes read.
     */
    static void
    handle_read_encrypted_header(std::shared_ptr<socket_t> &socket, const boost::system::error_code &ec, std::size_t bytes) {
      BOOST_LOG(debug) << "handle_read_encrypted_header(): Handle read of size: "sv << bytes << " bytes"sv;

      auto sock_close = util::fail_guard([&socket]() {
        boost::system::error_code ec;
        socket->sock.close(ec);

        if (ec) {
          BOOST_LOG(error) << "RTSP: handle_read_encrypted_header(): Couldn't close tcp socket: "sv << ec.message();
        }
      });

      if (ec || bytes < sizeof(encrypted_rtsp_header_t)) {
        BOOST_LOG(error) << "RTSP: handle_read_encrypted_header(): Couldn't read from tcp socket: "sv << ec.message();

        if (socket->session) {
          respond(socket->sock, *socket->session, nullptr, 400, "BAD REQUEST", 0, {});
        }
        return;
      }

      auto header = (encrypted_rtsp_header_t *) socket->begin;
      if (!header->is_encrypted()) {
        BOOST_LOG(error) << "RTSP: handle_read_encrypted_header(): Rejecting unencrypted RTSP message"sv;

        if (socket->session) {
          respond(socket->sock, *socket->session, nullptr, 400, "BAD REQUEST", 0, {});
        }
        return;
      }

      auto payload_length = header->payload_length();

      // Check if we have enough space to read this message (the length is the peer's: it is checked without adding to it)
      if (!rtsp_message_fits(socket->msg_buf.size(), static_cast<std::size_t>(socket->begin - socket->msg_buf.data()), sizeof(*header), payload_length)) {
        BOOST_LOG(error) << describe_oversized_rtsp_message("handle_read_encrypted_header()"sv, socket->remote_address, std::uint64_t { sizeof(*header) } + payload_length, socket->msg_buf.size());

        if (socket->session) {
          respond(socket->sock, *socket->session, nullptr, 400, "BAD REQUEST", 0, {});
        }
        return;
      }

      sock_close.disable();

      // Read the remainder of the header and full encrypted payload
      boost::asio::async_read(socket->sock, boost::asio::buffer(socket->begin + bytes, payload_length), boost::bind(&socket_t::handle_read_encrypted_message, socket->shared_from_this(), boost::asio::placeholders::error, boost::asio::placeholders::bytes_transferred));
    }

    /**
     * @brief Handle the final read of the content of an encrypted message.
     * @param socket The socket the message was received on.
     * @param ec The error code of the read operation.
     * @param bytes The number of bytes read.
     */
    static void
    handle_read_encrypted_message(std::shared_ptr<socket_t> &socket, const boost::system::error_code &ec, std::size_t bytes) {
      BOOST_LOG(debug) << "handle_read_encrypted(): Handle read of size: "sv << bytes << " bytes"sv;

      auto sock_close = util::fail_guard([&socket]() {
        boost::system::error_code ec;
        socket->sock.close(ec);

        if (ec) {
          BOOST_LOG(error) << "RTSP: handle_read_encrypted_message(): Couldn't close tcp socket: "sv << ec.message();
        }
      });

      auto header = (encrypted_rtsp_header_t *) socket->begin;
      auto payload_length = header->payload_length();
      auto seq = util::endian::big<std::uint32_t>(header->sequenceNumber);

      if (ec || bytes < payload_length) {
        BOOST_LOG(error) << "RTSP: handle_read_encrypted(): Couldn't read from tcp socket: "sv << ec.message();

        if (socket->session) {
          respond(socket->sock, *socket->session, nullptr, 400, "BAD REQUEST", 0, {});
        }
        return;
      }

      // We use the deterministic IV construction algorithm specified in NIST SP 800-38D
      // Section 8.2.1. The sequence number is our "invocation" field and the 'RC' in the
      // high bytes is the "fixed" field. Because each client provides their own unique
      // key, our values in the fixed field need only uniquely identify each independent
      // use of the client's key with AES-GCM in our code.
      //
      // The sequence number is 32 bits long which allows for 2^32 RTSP messages to be
      // received from each client before the IV repeats.
      crypto::aes_t iv(12);
      std::copy_n((uint8_t *) &seq, sizeof(seq), std::begin(iv));
      iv[10] = 'C';  // Client originated
      iv[11] = 'R';  // RTSP

      std::vector<uint8_t> plaintext;
      const auto tagged_cipher = std::string_view { (const char *) header->tag, sizeof(header->tag) + bytes };
      if (!socket->session) {
        auto claim = socket->claim_encrypted_fn(socket->remote_address, tagged_cipher, iv);
        socket->session = std::move(claim.session);
        plaintext = std::move(claim.plaintext);
      }
      else if (socket->session->rtsp_cipher->decrypt(tagged_cipher, plaintext, &iv)) {
        BOOST_LOG(error) << "Failed to verify RTSP message tag"sv;

        respond(socket->sock, *socket->session, nullptr, 400, "BAD REQUEST", 0, {});
        return;
      }

      if (!socket->session) {
        BOOST_LOG(warning) << "Unable to authenticate encrypted RTSP launch ticket from peer "sv << socket->remote_address;
        return;
      }

      msg_t req { new msg_t::element_type {} };
      if (auto status = parseRtspMessage(req.get(), (char *) plaintext.data(), plaintext.size())) {
        BOOST_LOG(error) << "Malformed RTSP message: ["sv << status << ']';

        respond(socket->sock, *socket->session, nullptr, 400, "BAD REQUEST", 0, {});
        return;
      }

      sock_close.disable();

      print_msg(req.get());

      socket->handle_data(std::move(req));
    }

    /**
     * @brief Queue an asynchronous read of the payload portion of a plaintext message.
     */
    void
    read_plaintext_payload() {
      if (begin == std::end(msg_buf)) {
        BOOST_LOG(error) << describe_oversized_rtsp_message("read_plaintext_payload()"sv, remote_address, static_cast<std::uint64_t>(begin - msg_buf.data()), msg_buf.size(), false);

        respond(sock, *session, nullptr, 400, "BAD REQUEST", 0, {});

        boost::system::error_code ec;
        sock.close(ec);
        if (ec) {
          BOOST_LOG(debug) << "Error closing socket: "sv << ec.message();
        }

        return;
      }

      sock.async_read_some(
        boost::asio::buffer(begin, (std::size_t) (std::end(msg_buf) - begin)),
        boost::bind(
          &socket_t::handle_plaintext_payload,
          shared_from_this(),
          boost::asio::placeholders::error,
          boost::asio::placeholders::bytes_transferred));
    }

    /**
     * @brief Handle the read of the payload portion of a plaintext message.
     * @param socket The socket the message was received on.
     * @param ec The error code of the read operation.
     * @param bytes The number of bytes read.
     */
    static void
    handle_plaintext_payload(std::shared_ptr<socket_t> &socket, const boost::system::error_code &ec, std::size_t bytes) {
      BOOST_LOG(debug) << "handle_plaintext_payload(): Handle read of size: "sv << bytes << " bytes"sv;

      auto sock_close = util::fail_guard([&socket]() {
        boost::system::error_code ec;
        socket->sock.close(ec);

        if (ec) {
          BOOST_LOG(error) << "RTSP: handle_plaintext_payload(): Couldn't close tcp socket: "sv << ec.message();
        }
      });

      if (ec) {
        BOOST_LOG(error) << "RTSP: handle_plaintext_payload(): Couldn't read from tcp socket: "sv << ec.message();

        return;
      }

      auto end = socket->begin + bytes;
      msg_t req { new msg_t::element_type {} };
      if (auto status = parseRtspMessage(req.get(), socket->msg_buf.data(), (std::size_t) (end - socket->msg_buf.data()))) {
        BOOST_LOG(error) << "Malformed RTSP message: ["sv << status << ']';

        respond(socket->sock, *socket->session, nullptr, 400, "BAD REQUEST", 0, {});
        return;
      }

      sock_close.disable();

      auto fg = util::fail_guard([&socket]() {
        socket->read_plaintext_payload();
      });

      auto content_length = 0;
      for (auto option = req->options; option != nullptr; option = option->next) {
        if ("Content-length"sv == option->option) {
          BOOST_LOG(debug) << "Found Content-Length: "sv << option->content << " bytes"sv;

          // If content_length > bytes read, then we need to store current data read,
          // to be appended by the next read.
          std::string_view content { option->content };
          auto begin = std::find_if(std::begin(content), std::end(content), [](auto ch) {
            return (bool) std::isdigit(ch);
          });

          content_length = util::from_chars(begin, std::end(content));
          break;
        }
      }

      if (end - socket->crlf >= content_length) {
        if (end - socket->crlf > content_length) {
          BOOST_LOG(warning) << "(end - socket->crlf) > content_length -- "sv << (std::size_t) (end - socket->crlf) << " > "sv << content_length;
        }

        fg.disable();
        print_msg(req.get());

        socket->handle_data(std::move(req));
      }

      socket->begin = end;
    }

    /**
     * @brief Handle the read of the header portion of a plaintext message.
     * @param socket The socket the message was received on.
     * @param ec The error code of the read operation.
     * @param bytes The number of bytes read.
     */
    static void
    handle_read_plaintext(std::shared_ptr<socket_t> &socket, const boost::system::error_code &ec, std::size_t bytes) {
      BOOST_LOG(debug) << "handle_read_plaintext(): Handle read of size: "sv << bytes << " bytes"sv;

      if (ec) {
        BOOST_LOG(error) << "RTSP: handle_read_plaintext(): Couldn't read from tcp socket: "sv << ec.message();

        boost::system::error_code ec;
        socket->sock.close(ec);

        if (ec) {
          BOOST_LOG(error) << "RTSP: handle_read_plaintext(): Couldn't close tcp socket: "sv << ec.message();
        }

        return;
      }

      auto fg = util::fail_guard([&socket]() {
        socket->read();
      });

      auto begin = socket->msg_buf.data();
      auto end = socket->begin + bytes;
      auto buf_size = static_cast<std::size_t>(end - begin);

      constexpr auto needle = "\r\n\r\n"sv;

      auto it = std::search(begin, end, std::begin(needle), std::end(needle));
      if (it == end) {
        socket->begin = end;

        return;
      }

      // Emulate read completion for payload data
      socket->begin = it + needle.size();
      socket->crlf = socket->begin;
      buf_size = end - socket->begin;

      fg.disable();
      handle_plaintext_payload(socket, ec, buf_size);
    }

    void
    handle_data(msg_t &&req) {
      handshake_timer.cancel();
      handle_data_fn(sock, *session, std::move(req));
    }

    std::function<void(tcp::socket &sock, launch_session_t &, msg_t &&)> handle_data_fn;
    claim_plaintext_fn_t claim_plaintext_fn;
    claim_encrypted_fn_t claim_encrypted_fn;
    release_claim_fn_t release_claim_fn;

    tcp::socket sock;
    boost::asio::steady_timer handshake_timer;

    std::array<char, RTSP_MAX_MESSAGE_SIZE> msg_buf;

    char *crlf;
    char *begin = msg_buf.data();
    std::uint32_t initial_type_and_length { 0 };
    std::string remote_address;

    std::shared_ptr<launch_session_t> session;
  };

  class rtsp_server_t {
  public:
    ~rtsp_server_t() {
      clear();
    }

    std::shared_ptr<socket_t>
    make_socket() {
      return std::make_shared<socket_t>(
        io_context,
        [this](tcp::socket &sock, launch_session_t &session, msg_t &&msg) {
          handle_msg(sock, session, std::move(msg));
        },
        [this](std::string_view remote_address) {
          return _launch_sessions.claim_plaintext(remote_address);
        },
        [this](std::string_view remote_address, std::string_view tagged_cipher, crypto::aes_t iv) {
          return _launch_sessions.claim_encrypted(remote_address, tagged_cipher, std::move(iv));
        },
        [this](std::uint32_t launch_session_id) {
          if (_launch_sessions.release(launch_session_id, config::stream.ping_timeout)) {
            schedule_pending_prune();
          }
        });
    }

    int
    bind(net::af_e af, std::uint16_t port, boost::system::error_code &ec) {
      acceptor.open(net::bind_uses_ipv4(af) ? tcp::v4() : tcp::v6(), ec);
      if (ec) {
        return -1;
      }

      acceptor.set_option(boost::asio::socket_base::reuse_address { true });

      auto bind_addr_str = net::get_bind_address(af);
      const auto bind_addr = boost::asio::ip::make_address(bind_addr_str, ec);
      if (ec) {
        BOOST_LOG(error) << "Invalid bind address: "sv << bind_addr_str << " - " << ec.message();
        return -1;
      }

      acceptor.bind(tcp::endpoint(bind_addr, port), ec);
      if (ec) {
        return -1;
      }

      acceptor.listen(4096, ec);
      if (ec) {
        return -1;
      }

      accept_next();
      return 0;
    }

    void
    handle_msg(tcp::socket &sock, launch_session_t &session, msg_t &&req) {
      // Every step is timed against the launch request and the step before it: a slow connect shows here whether the
      // host spent the time in a handler or the client spent it between two requests.
      const auto step_begin = std::chrono::steady_clock::now();
      const std::string step_name = std::string { req->message.request.command ? std::string_view { req->message.request.command } : std::string_view {} } +
                                    ' ' + std::string { req->message.request.target ? std::string_view { req->message.request.target } : std::string_view {} };
      auto func = _map_cmd_cb.find(req->message.request.command);
      if (func != std::end(_map_cmd_cb)) {
        func->second(this, sock, session, std::move(req));
      }
      else {
        cmd_not_found(sock, session, std::move(req));
      }
      {
        const auto step_end = std::chrono::steady_clock::now();
        const auto millis = [](std::chrono::steady_clock::duration d) {
          return std::chrono::duration_cast<std::chrono::milliseconds>(d).count();
        };
        BOOST_LOG(info) << "RTSP "sv << step_name << ": handled in "sv << millis(step_end - step_begin) << " ms, "sv
                        << millis(step_begin - session.last_rtsp_step) << " ms after the previous step, "sv
                        << millis(step_begin - session.created) << " ms after the launch request"sv;
        session.last_rtsp_step = step_end;
      }

      boost::system::error_code ec;
      sock.shutdown(boost::asio::socket_base::shutdown_type::shutdown_both, ec);
      if (ec) {
        BOOST_LOG(debug) << "Error shutting down socket: "sv << ec.message();
      }
    }

    void
    handle_accept(const boost::system::error_code &ec) {
      if (streaming::accept_was_cancelled(ec) || io_context.stopped()) {
        return;
      }

      if (ec) {
        // Only the pending accept failed. Keep active streams and launch tickets intact.
        next_socket.reset();
        BOOST_LOG(warning) << "RTSP accept failed ("sv << ec.message() << "), retrying in "sv << retry_delay.count() << " ms"sv;
        retry_timer.expires_after(retry_delay);
        retry_delay = std::min(retry_delay * 2, 2000ms);
        retry_timer.async_wait([this](const boost::system::error_code &timer_error) {
#ifdef SUNSHINE_TESTS
          retry_completion_error = timer_error;
#endif
          if (!timer_error) {
            accept_next();
          }
        });
        return;
      }

      retry_delay = initial_retry_delay;
      auto socket = std::move(next_socket);

      boost::system::error_code remote_ec;
      const auto remote_endpoint = socket->sock.remote_endpoint(remote_ec);
      const auto remote_address = remote_ec ? std::string {} : net::addr_to_normalized_string(remote_endpoint.address());
      if (remote_ec) {
        BOOST_LOG(debug) << "Unable to resolve RTSP peer address: "sv << remote_ec.message();
      }

      socket->start(remote_address, config::stream.ping_timeout);

      accept_next();
    }

    void
    accept_next() {
      if (io_context.stopped() || !acceptor.is_open()) return;
      next_socket = make_socket();
      acceptor.async_accept(next_socket->sock, [this](const auto &ec) {
        handle_accept(ec);
      });
    }

    void
    map(const std::string_view &type, cmd_func_t cb) {
      _map_cmd_cb.emplace(type, std::move(cb));
    }

    /**
     * @brief Launch a new streaming session.
     * @note If the client does not begin streaming within the ping_timeout,
     *       the session will be discarded.
     * @param launch_session Streaming session information.
     */
    launch_ticket_register_e
    session_raise(std::shared_ptr<launch_session_t> launch_session) {
      if (!launch_session) {
        return launch_ticket_register_e::global_limit;
      }
      if (!launch_session->client_cert_uuid.empty() && !nvhttp::is_client_enabled(launch_session->client_cert_uuid)) {
        return launch_ticket_register_e::denied;
      }

      const auto result = _launch_sessions.register_session(
        std::move(launch_session), config::stream.ping_timeout);
      if (result == launch_ticket_register_e::accepted || result == launch_ticket_register_e::replaced) {
        schedule_pending_prune();
      }
      return result;
    }

    /**
     * @brief Clear state for the oldest launch session.
     * @param launch_session_id The ID of the session to clear.
     */
    void
    session_clear(uint32_t launch_session_id) {
      _launch_sessions.erase(launch_session_id);
    }

    /**
     * @brief Get the number of active sessions.
     * @return Count of active sessions.
     */
    int
    session_count() {
      auto lg = _session_slots.lock();
      return _session_slots->size();
    }

    int
    pending_session_count() {
      return static_cast<int>(_launch_sessions.size());
    }

    bool
    activate_launch_session(std::uint32_t launch_session_id) {
      return _launch_sessions.activate(launch_session_id);
    }

    void
    schedule_pending_prune() {
      boost::asio::post(io_context, [this]() {
        raised_timer.expires_after(config::stream.ping_timeout);
        raised_timer.async_wait([this](const boost::system::error_code &ec) {
          if (!ec) {
            const auto pruned = _launch_sessions.prune();
            if (pruned != 0) {
              BOOST_LOG(debug) << "Expired "sv << pruned << " pending RTSP launch ticket(s)"sv;
            }
            restore_deferred_display_state_async();
          }
          else if (ec != boost::asio::error::operation_aborted) {
            BOOST_LOG(debug) << "Timer error: "sv << ec.message();
          }
        });
      });
    }

    launch_session_manager_t _launch_sessions;

    /**
     * @brief Clear launch sessions.
     * @param all If true, clear all sessions. Otherwise, only clear timed out and stopped sessions.
     * @examples
     * clear(false);
     * @examples_end
     */
    void
    clear(bool all = true, stream::session::stop_reason_e reason = stream::session::stop_reason_e::host_terminate) {
      if (all) {
        _launch_sessions.clear();
      }
      else {
        _launch_sessions.prune();
      }

      std::vector<std::shared_ptr<stream::session_t>> sessions_to_join;
      std::optional<joining_sessions_guard_t> joining_guard;
      {
        auto lg = _session_slots.lock();

        for (auto i = _session_slots->begin(); i != _session_slots->end();) {
          auto &slot = *(*i);
          if (all || stream::session::state(slot) == stream::session::state_e::STOPPING) {
            stream::session::stop(slot, reason);
            sessions_to_join.push_back(*i);
            i = _session_slots->erase(i);
          }
          else {
            i++;
          }
        }

        // Created under the table lock, so nobody can see the sessions gone before the count is up.
        if (!sessions_to_join.empty()) {
          joining_guard.emplace();
        }
      }

      // join 可能等待编码和网络线程，等待期间不能持有会话表锁，
      // 否则其他 RTSP/NVHTTP 请求也会被一起堵住。
      for (const auto &session : sessions_to_join) {
        stream::session::join(*session);
      }

      if (joining_guard) {
        // Release the count first, so that the re-check sees the joins as finished.
        joining_guard.reset();
        restore_deferred_display_state_async();
      }
    }

    void
    terminate_sessions_async(stream::session::stop_reason_e reason, boost::function<void()> completion) {
      boost::asio::post(io_context, [this, reason, completion = std::move(completion)]() mutable {
        try {
          clear(true, reason);
        }
        catch (const std::exception &e) {
          BOOST_LOG(error) << "Failed to terminate streaming sessions asynchronously: "sv << e.what();
        }
        catch (...) {
          BOOST_LOG(error) << "Failed to terminate streaming sessions asynchronously"sv;
        }

        try {
          if (completion) {
            completion();
          }
        }
        catch (const std::exception &e) {
          BOOST_LOG(error) << "Streaming session termination callback failed: "sv << e.what();
        }
        catch (...) {
          BOOST_LOG(error) << "Streaming session termination callback failed"sv;
        }
      });
    }

    void
    terminate_client_sessions(const std::string &uuid) {
      _launch_sessions.erase_client(uuid);
      boost::asio::post(io_context, [this, uuid]() {
        auto lock = _session_slots.lock();
        for (const auto &session : *_session_slots) {
          if (stream::session::belongs_to_client(*session, uuid)) {
            stream::session::stop(*session, stream::session::stop_reason_e::host_terminate);
          }
        }
      });
    }

    void
    terminate_sessions_async_if(
      stream::session::stop_reason_e reason,
      boost::function<bool()> predicate,
      boost::function<void(bool)> completion) {
      boost::asio::post(io_context, [this, reason, predicate = std::move(predicate), completion = std::move(completion)]() mutable {
        bool termination_started { false };
        try {
          if (!predicate || predicate()) {
            termination_started = true;
            clear(true, reason);
          }
          else {
            BOOST_LOG(debug) << "Skipped asynchronous streaming termination because its precondition changed"sv;
          }
        }
        catch (const std::exception &e) {
          BOOST_LOG(error) << "Failed to terminate streaming sessions asynchronously: "sv << e.what();
        }
        catch (...) {
          BOOST_LOG(error) << "Failed to terminate streaming sessions asynchronously"sv;
        }

        try {
          if (completion) {
            completion(termination_started);
          }
        }
        catch (const std::exception &e) {
          BOOST_LOG(error) << "Streaming session termination callback failed: "sv << e.what();
        }
        catch (...) {
          BOOST_LOG(error) << "Streaming session termination callback failed"sv;
        }
      });
    }

    /**
     * @brief Removes the provided session from the set of sessions.
     * @param session The session to remove.
     */
    void
    remove(const std::shared_ptr<stream::session_t> &session) {
      auto lg = _session_slots.lock();
      _session_slots->erase(session);
    }

    /**
     * @brief Inserts the provided session into the set of sessions.
     * @param session The session to insert.
     */
    void
    insert(const std::shared_ptr<stream::session_t> &session) {
      auto lg = _session_slots.lock();
      _session_slots->emplace(session);
      BOOST_LOG(info) << "New streaming session started [active sessions: "sv << _session_slots->size() << ']';
    }

    /**
     * @brief Runs an iteration of the RTSP server loop
     */
    void
    iterate() {
      // If we have a session, we will return to the server loop every
      // 500ms to allow session cleanup to happen.
      if (session_count() > 0) {
        io_context.run_one_for(500ms);
      }
      else {
        io_context.run_one();
      }
    }

    /**
     * @brief Wake the RTSP thread without closing the acceptor from another thread.
     */
    void
    stop() {
      io_context.stop();
    }

    void
    close() {
      retry_timer.cancel();
      acceptor.close();
      clear();
    }

  private:
#ifdef SUNSHINE_TESTS
    friend void test_accept_error(const boost::system::error_code &, void (*)(asio::io_context &, tcp::endpoint));
    friend bool test_shutdown_during_retry();
    boost::system::error_code retry_completion_error;
#endif
    std::unordered_map<std::string_view, cmd_func_t> _map_cmd_cb;

    sync_util::sync_t<std::set<std::shared_ptr<stream::session_t>>> _session_slots;

    boost::asio::io_context io_context;
    tcp::acceptor acceptor { io_context };
    static constexpr auto initial_retry_delay = 100ms;
    std::chrono::milliseconds retry_delay { initial_retry_delay };
    asio::steady_timer retry_timer { io_context };  // Independent of launch ticket expiration.
    boost::asio::steady_timer raised_timer { io_context };

    std::shared_ptr<socket_t> next_socket;
  };

  rtsp_server_t server {};

  launch_ticket_register_e
  launch_session_raise(std::shared_ptr<launch_session_t> launch_session) {
    return server.session_raise(std::move(launch_session));
  }

  void
  launch_session_clear(uint32_t launch_session_id) {
    server.session_clear(launch_session_id);
  }

  int
  session_count() {
    // Ensure session_count is up-to-date
    server.clear(false);

    return server.session_count();
  }

  int
  pending_session_count() {
    return server.pending_session_count();
  }

  bool
  session_starting_or_active() {
    return session_starting() || server.session_count() != 0;
  }

  bool
  session_starting() {
    return launch_preparations.load() != 0 || server.pending_session_count() != 0;
  }

  bool
  session_busy() {
    return session_starting_or_active() || joining_sessions.load() != 0;
  }

  void
  terminate_sessions_async(stream::session::stop_reason_e reason, boost::function<void()> completion) {
    server.terminate_sessions_async(reason, std::move(completion));
  }

  void
  terminate_client_sessions(const std::string &uuid) {
    server.terminate_client_sessions(uuid);
  }

  void
  terminate_sessions_async_if(
    stream::session::stop_reason_e reason,
    boost::function<bool()> predicate,
    boost::function<void(bool)> completion) {
    server.terminate_sessions_async_if(reason, std::move(predicate), std::move(completion));
  }

  int
  send(tcp::socket &sock, const std::string_view &sv) {
    std::size_t bytes_send = 0;

    while (bytes_send != sv.size()) {
      boost::system::error_code ec;
      bytes_send += sock.send(boost::asio::buffer(sv.substr(bytes_send)), 0, ec);

      if (ec) {
        BOOST_LOG(error) << "RTSP: Couldn't send data over tcp socket: "sv << ec.message();
        return -1;
      }
    }

    return 0;
  }

  void
  respond(tcp::socket &sock, launch_session_t &session, msg_t &resp) {
    auto payload = std::make_pair(resp->payload, resp->payloadLength);

    // Restore response message for proper destruction
    auto lg = util::fail_guard([&]() {
      resp->payload = payload.first;
      resp->payloadLength = payload.second;
    });

    resp->payload = nullptr;
    resp->payloadLength = 0;

    int serialized_len;
    util::c_ptr<char> raw_resp { serializeRtspMessage(resp.get(), &serialized_len) };
    BOOST_LOG(debug)
      << "---Begin Response---"sv << std::endl
      << std::string_view { raw_resp.get(), (std::size_t) serialized_len } << std::endl
      << std::string_view { payload.first, (std::size_t) payload.second } << std::endl
      << "---End Response---"sv << std::endl;

    // Encrypt the RTSP message if encryption is enabled
    if (session.rtsp_cipher) {
      // We use the deterministic IV construction algorithm specified in NIST SP 800-38D
      // Section 8.2.1. The sequence number is our "invocation" field and the 'RH' in the
      // high bytes is the "fixed" field. Because each client provides their own unique
      // key, our values in the fixed field need only uniquely identify each independent
      // use of the client's key with AES-GCM in our code.
      //
      // The sequence number is 32 bits long which allows for 2^32 RTSP messages to be
      // sent to each client before the IV repeats.
      crypto::aes_t iv(12);
      session.rtsp_iv_counter++;
      std::copy_n((uint8_t *) &session.rtsp_iv_counter, sizeof(session.rtsp_iv_counter), std::begin(iv));
      iv[10] = 'H';  // Host originated
      iv[11] = 'R';  // RTSP

      // Allocate the message with an empty header and reserved space for the payload
      auto payload_length = serialized_len + payload.second;
      std::vector<uint8_t> message(sizeof(encrypted_rtsp_header_t));
      message.reserve(message.size() + payload_length);

      // Copy the complete plaintext into the message
      std::copy_n(raw_resp.get(), serialized_len, std::back_inserter(message));
      std::copy_n(payload.first, payload.second, std::back_inserter(message));

      // Initialize the message header
      auto header = (encrypted_rtsp_header_t *) message.data();
      header->typeAndLength = util::endian::big<std::uint32_t>(encrypted_rtsp_header_t::ENCRYPTED_MESSAGE_TYPE_BIT + payload_length);
      header->sequenceNumber = util::endian::big<std::uint32_t>(session.rtsp_iv_counter);

      // Encrypt the RTSP message in place
      session.rtsp_cipher->encrypt(std::string_view { (const char *) header->payload(), (std::size_t) payload_length }, header->tag, &iv);

      // Send the full encrypted message
      send(sock, std::string_view { (char *) message.data(), message.size() });
    }
    else {
      std::string_view tmp_resp { raw_resp.get(), (size_t) serialized_len };

      // Send the plaintext RTSP message header
      if (send(sock, tmp_resp)) {
        return;
      }

      // Send the plaintext RTSP message payload (if present)
      send(sock, std::string_view { payload.first, (std::size_t) payload.second });
    }
  }

  void
  respond(tcp::socket &sock, launch_session_t &session, POPTION_ITEM options, int statuscode, const char *status_msg, int seqn, const std::string_view &payload) {
    msg_t resp { new msg_t::element_type };
    createRtspResponse(resp.get(), nullptr, 0, const_cast<char *>("RTSP/1.0"), statuscode, const_cast<char *>(status_msg), seqn, options, const_cast<char *>(payload.data()), (int) payload.size());

    respond(sock, session, resp);
  }

  void
  cmd_not_found(tcp::socket &sock, launch_session_t &session, msg_t &&req) {
    respond(sock, session, nullptr, 404, "NOT FOUND", req->sequenceNumber, {});
  }

  void
  cmd_option(rtsp_server_t *server, tcp::socket &sock, launch_session_t &session, msg_t &&req) {
    OPTION_ITEM option {};

    // I know these string literals will not be modified
    option.option = const_cast<char *>("CSeq");

    auto seqn_str = std::to_string(req->sequenceNumber);
    option.content = const_cast<char *>(seqn_str.c_str());

    respond(sock, session, &option, 200, "OK", req->sequenceNumber, {});
  }

#ifdef SUNSHINE_TESTS
  // Drive the real listener on an ephemeral port without touching the global server.
  void
  test_accept_error(const boost::system::error_code &ec, void (*probe)(asio::io_context &, tcp::endpoint)) {
    rtsp_server_t listener;
    listener.acceptor.open(tcp::v4());
    listener.acceptor.bind({ asio::ip::address_v4::loopback(), 0 });
    listener.acceptor.listen();
    listener.map("OPTIONS"sv, &cmd_option);
    auto ticket = std::make_shared<launch_session_t>();
    ticket->id = 1;
    ticket->rtsp_peer_address = "127.0.0.1";
    listener._launch_sessions.register_session(ticket, 10s);
    listener.next_socket = listener.make_socket();
    listener.handle_accept(ec);
    probe(listener.io_context, listener.acceptor.local_endpoint());
    listener.close();
  }

  bool
  test_shutdown_during_retry() {
    rtsp_server_t listener;
    listener.acceptor.open(tcp::v4());
    // Keep the retry pending even if a busy test runner pauses before close().
    listener.retry_delay = 30s;
    listener.handle_accept(asio::error::no_descriptors);
    listener.stop();
    if (!listener.io_context.stopped() || !listener.acceptor.is_open()) return false;
    listener.close();
    listener.io_context.restart();
    if (listener.io_context.run_one_for(1s) != 1) return false;
    return listener.retry_completion_error == asio::error::operation_aborted &&
           !listener.acceptor.is_open() && !listener.next_socket;
  }
#endif

  static bool
  supports_video_ccfb(const launch_session_t &session) {
#ifdef _WIN32
    if (session.direct_usb_video) return false;
#endif
    return !session.control_only;
  }

  void
  cmd_describe(rtsp_server_t *server, tcp::socket &sock, launch_session_t &session, msg_t &&req) {
    OPTION_ITEM option {};

    // I know these string literals will not be modified
    option.option = const_cast<char *>("CSeq");

    auto seqn_str = std::to_string(req->sequenceNumber);
    option.content = const_cast<char *>(seqn_str.c_str());

    std::stringstream ss;

    // Tell the client about our supported features
    {
      auto caps = (uint32_t) platf::get_capabilities(session.client_gamepad);
      // Advertise clipboard sync only when the user opted in AND a user-session
      // GUI agent is currently subscribed; otherwise the client would attempt
      // sync into a black hole.
      {
        // The decision is made once per session, here, so a client that reports "clipboard does not work" can be answered from the log: say why it was not offered.
        auto &clipboard = clipboard_bridge::bridge_t::instance();
        std::int64_t agent_age_ms = -1;
        const auto offer = config::input.clipboard_sync ? clipboard.agent_state(&agent_age_ms) : clipboard_bridge::offer_e::off_config;
        clipboard.note_offer(session.id, offer);
        if (offer == clipboard_bridge::offer_e::offered) {
          caps |= platf::platform_caps::clipboard_text | platf::platform_caps::clipboard_image;
        }
        else {
          BOOST_LOG(info) << "Clipboard sync is not offered to this client: "sv << clipboard_bridge::offer_name(offer)
                          << (agent_age_ms >= 0 ? ", the Panel agent was last heard "s + std::to_string(agent_age_ms / 1000) + " s ago"s : ", the Panel agent has not checked in since the service started"s);
        }
      }
      if (cursor_channel::producer_available()) {
        caps |= platf::platform_caps::cursor_shape;
      }
      if (text_context::bridge_t::instance().gui_alive()) {
        caps |= platf::platform_caps::remote_text_context;
      }
      if (session.rtsp_cipher) {
        caps |= platf::platform_caps::endpoint_auto_refresh;
        ss << "a=x-ss-general.endpointAutoRefreshVersion:1" << std::endl;
      }
      if (platf::query_session_locked().has_value()) {
        caps |= platf::platform_caps::host_session_state;
      }
      caps |= platf::platform_caps::bitrate_callback;
      ss << "a=x-ss-general.featureFlags:" << caps << std::endl;
#ifdef _WIN32
      if (config::input.mouse && (caps & platf::platform_caps::pen_touch)) {
        ss << "a=x-ss-general.penBarrelRoll:1" << std::endl;
      }
#endif
    }

    // DualSense control extensions (0x5515 output, 0x5516 input status). The namespace is a
    // versioned string, not a capability bit; a client that does not know it ignores the line.
    ss << "a=" << ds5::control_extension::host_attribute << ':' << ds5::control_extension::host_answer << std::endl;

    // Always request new control stream encryption if the client supports it
    uint32_t encryption_flags_supported = SS_ENC_CONTROL_V2 | SS_ENC_AUDIO | SS_ENC_MIC;
    uint32_t encryption_flags_requested = SS_ENC_CONTROL_V2;

    // Determine the encryption desired for this remote endpoint
    auto encryption_mode = net::encryption_mode_for_address(sock.remote_endpoint().address());
    if (encryption_mode != config::ENCRYPTION_MODE_NEVER) {
      // Advertise support for video encryption if it's not disabled
      encryption_flags_supported |= SS_ENC_VIDEO;

      // If it's mandatory, also request it to enable use if the client
      // didn't explicitly opt in, but it otherwise has support.
      if (encryption_mode == config::ENCRYPTION_MODE_MANDATORY) {
        encryption_flags_requested |= SS_ENC_VIDEO | SS_ENC_AUDIO | SS_ENC_MIC;
      }
      else {
        // Even if not mandatory, request audio and mic encryption if encryption is enabled
        // This ensures clients that check encryptionRequested will enable audio and MIC encryption
        encryption_flags_requested |= SS_ENC_AUDIO | SS_ENC_MIC;
      }
    }

    // Report supported and required encryption flags
    unsigned live_requests = 0;
    for (auto item = req->options; item; item = item->next) {
      if (boost::iequals(item->option, "X-ML-Mat-Live")) {
        if (std::string_view(item->content) != "1") {
          live_requests = 2;
          break;
        }
        ++live_requests;
      }
    }
    if (live_requests == 1 && !session.mat_live_described && config::audio.stream && !session.control_only) {
      session.mat_live_described = true;
      try {
        if (config::audio.mat_live) session.mat_live = spatial_transport::prepare_live(spatial_audio::mat_auto_pipe, {});
      }
      catch (const std::exception &e) {
        BOOST_LOG(warning) << "Live MAT not ready; client may select Opus: " << e.what();
      }
    }
    if (live_requests == 1 && session.mat_live) ss << spatial_transport::describe_live(*session.mat_live);

    ss << "a=x-ss-general.encryptionSupported:" << encryption_flags_supported << std::endl;
    ss << "a=x-ss-video[0].bitDepthVersion:1" << std::endl;
    ss << "a=x-ss-video[0].fecControlVersion:1" << std::endl;
    if (supports_video_ccfb(session)) {
      ss << "a=" CCFB_HOST_ATTRIBUTE ":1" << std::endl;
    }
    ss << "a=x-ss-general.encryptionRequested:" << encryption_flags_requested << std::endl;

    // 记录加密请求状态用于调试
    BOOST_LOG(info) << "RTSP DESCRIBE encryption flags: supported=0x" << std::hex << encryption_flags_supported << std::dec
                    << ", requested=0x" << std::hex << encryption_flags_requested << std::dec
                    << " (CONTROL_V2=" << ((encryption_flags_requested & SS_ENC_CONTROL_V2) ? "1" : "0")
                    << ", VIDEO=" << ((encryption_flags_requested & SS_ENC_VIDEO) ? "1" : "0")
                    << ", AUDIO=" << ((encryption_flags_requested & SS_ENC_AUDIO) ? "1" : "0")
                    << ", MIC=" << ((encryption_flags_requested & SS_ENC_MIC) ? "1" : "0") << ")";

    if (video::last_encoder_probe_supported_ref_frames_invalidation) {
      ss << "a=x-nv-video[0].refPicInvalidation:1"sv << std::endl;
    }

    if (video::active_hevc_mode != 1) {
      ss << "sprop-parameter-sets=AAAAAU"sv << std::endl;
    }

    if (video::active_av1_mode != 1) {
      ss << "a=rtpmap:98 AV1/90000"sv << std::endl;
    }

#ifdef _WIN32
    // Clients that do not advertise CAPABILITY_PYROWAVE ignore this Windows
    // extension and negotiate one of the legacy formats below. The advertisement
    // is optimistic: the client's capability is not visible until ANNOUNCE, so
    // the runtime probe runs (in its own process, once) only when a client
    // actually selects the format there. A host whose probe fails stops
    // advertising for the rest of the process, and the client falls back to a
    // legacy format on its next connection.
    if (pyrowave::may_advertise()) {
      // Select PyroWave only through the versioned x-ss-pyrowave contract.
      // Do not put its out-of-range numeric ID in the legacy bitStreamFormat
      // attribute, which older clients may parse.
      ss << "a=x-ss-pyrowave.protocolVersion:" << LI_PYROWAVE_PROTOCOL_VERSION << std::endl;
      ss << "a=x-ss-pyrowave.bitstreamVersion:" << LI_PYROWAVE_BITSTREAM_VERSION << std::endl;
      ss << "a=x-ss-pyrowave.payloadVersion:" << LI_PYROWAVE_PAYLOAD_VERSION << std::endl;
      ss << "a=x-ss-pyrowave.capabilityFlags:"
         << (LI_PYROWAVE_CAPABILITY_REASSEMBLY |
              LI_PYROWAVE_CAPABILITY_FRAME_DEADLINE |
              LI_PYROWAVE_CAPABILITY_BLOCK_AWARE_FEC |
              LI_PYROWAVE_CAPABILITY_FRAME_METADATA |
              LI_PYROWAVE_CAPABILITY_SDR_BT709_YUV420 |
              LI_PYROWAVE_CAPABILITY_YUV_FULL_RANGE |
              LI_PYROWAVE_CAPABILITY_YUV_LIMITED_RANGE |
              LI_PYROWAVE_CAPABILITY_HDR10_PQ_BT2020 |
              LI_PYROWAVE_CAPABILITY_HLG_BT2020 |
              LI_PYROWAVE_CAPABILITY_DYNAMIC_HDR_MAPPING)
         << std::endl;
      ss << "a=x-ss-pyrowave.maxPacketSize:" << LI_PYROWAVE_MAX_PACKET_SIZE << std::endl;
    }
#endif

    if (!session.surround_params.empty()) {
      // If we have our own surround parameters, advertise them twice first
      ss << "a=fmtp:97 surround-params="sv << session.surround_params << std::endl;
      ss << "a=fmtp:97 surround-params="sv << session.surround_params << std::endl;
    }

    // 添加麦克风流支持（仅在启用时）
    if (config::audio.stream_mic) {
      ss << "m=audio " << net::map_port(stream::MIC_STREAM_PORT) << " RTP/AVP 96" << std::endl;
      ss << "a=rtpmap:96 opus/48000/2" << std::endl;
      ss << "a=fmtp:96 minptime=20;useinbandfec=1" << std::endl;
      ss << "a=ptime:20" << std::endl;
      ss << "a=maxptime:20" << std::endl;
    }

    for (int x = 0; x < audio::MAX_STREAM_CONFIG; ++x) {
      auto &stream_config = audio::stream_configs[x];
      std::uint8_t mapping[platf::speaker::MAX_SPEAKERS];

      auto mapping_p = stream_config.mapping;

      /**
       * GFE advertises incorrect mapping for normal quality configurations,
       * as a result, Moonlight rotates all channels from index '3' to the right
       * To work around this, rotate channels to the left from index '3'
       */
      if (x == audio::SURROUND51 || x == audio::SURROUND71) {
        std::copy_n(mapping_p, stream_config.channelCount, mapping);
        std::rotate(mapping + 3, mapping + 4, mapping + stream_config.channelCount);

        mapping_p = mapping;
      }

      // For channel counts > 8 (e.g., 7.1.4 with 12 channels), use comma-delimited format
      // because mapping values can exceed single digits (e.g., 10, 11)
      if (stream_config.channelCount > 8) {
        ss << "a=fmtp:97 surround-params="sv << stream_config.channelCount;

        // Use comma-delimited format: channelCount,streams,coupledStreams,m0,m1,...
        ss << ',' << (int) stream_config.streams << ',' << (int) stream_config.coupledStreams;

        std::for_each_n(mapping_p, stream_config.channelCount, [&ss](std::uint8_t val) {
          ss << ',' << (int) val;
        });
      }
      else {
        ss << "a=fmtp:97 surround-params="sv << stream_config.channelCount << stream_config.streams << stream_config.coupledStreams;

        std::for_each_n(mapping_p, stream_config.channelCount, [&ss](std::uint8_t digit) {
          ss << (char) (digit + '0');
        });
      }

      ss << std::endl;
    }

    respond(sock, session, &option, 200, "OK", req->sequenceNumber, ss.str());
  }

  void
  cmd_setup(rtsp_server_t *server, tcp::socket &sock, launch_session_t &session, msg_t &&req) {
    OPTION_ITEM options[4] {};

    auto &seqn = options[0];
    auto &session_option = options[1];
    auto &port_option = options[2];
    auto &payload_option = options[3];

    seqn.option = const_cast<char *>("CSeq");

    auto seqn_str = std::to_string(req->sequenceNumber);
    seqn.content = const_cast<char *>(seqn_str.c_str());

    std::string_view target { req->message.request.target };
    auto begin = std::find(std::begin(target), std::end(target), '=') + 1;
    auto end = std::find(begin, std::end(target), '/');
    std::string_view type { begin, (size_t) std::distance(begin, end) };

    std::uint16_t port;
    if (type == "audio"sv) {
      session.setup_audio = true;
      port = net::map_port(stream::AUDIO_STREAM_PORT);
    }
    else if (type == "video"sv) {
      session.setup_video = true;
      port = net::map_port(stream::VIDEO_STREAM_PORT);
    }
    else if (type == "control"sv) {
      session.setup_control = true;
      port = net::map_port(stream::CONTROL_PORT);
    }
    else if (type == "mic"sv) {
      port = net::map_port(stream::MIC_STREAM_PORT);
      if (config::audio.stream_mic) {
        session.enable_mic = true;
        session.setup_mic = true;
      }
      else {
        // 兼容未检查 SDP 仍请求麦克风的客户端，但不授权接收麦克风数据。
        session.enable_mic = false;
        session.setup_mic = false;
        BOOST_LOG(info) << "Ignoring microphone SETUP while microphone streaming is disabled"sv;
      }
    }
    else {
      cmd_not_found(sock, session, std::move(req));

      return;
    }

    seqn.next = &session_option;

    session_option.option = const_cast<char *>("Session");
    session_option.content = const_cast<char *>("DEADBEEFCAFE;timeout = 90");

    session_option.next = &port_option;

    // Moonlight merely requires 'server_port=<port>'
    auto port_value = "server_port=" + std::to_string(port);

    port_option.option = const_cast<char *>("Transport");
    port_option.content = port_value.data();

    // Send identifiers that will be echoed in the other connections
    auto connect_data = std::to_string(session.control_connect_data);
    if (type == "control"sv) {
      payload_option.option = const_cast<char *>("X-SS-Connect-Data");
      payload_option.content = connect_data.data();
    }
    else {
      payload_option.option = const_cast<char *>("X-SS-Ping-Payload");
      payload_option.content = session.av_ping_payload.data();
    }

    port_option.next = &payload_option;

    respond(sock, session, &seqn, 200, "OK", req->sequenceNumber, {});
  }

  /**
   * The X-SS-Dynamic-HDR response option chain. Both the first ANNOUNCE and
   * its idempotent retry must return the same headers — a retrying client
   * has no other way to learn the host's selection — so the chain is built
   * from the result stored on the launch session. The strings live in this
   * object, which must outlive the respond() call it is attached to.
   */
  struct dynamic_hdr_response_headers_t {
    std::string format_value;
    std::string fallback_value;
    OPTION_ITEM format_item {};
    OPTION_ITEM fallback_item {};
    OPTION_ITEM endpoint_refresh_item {};
    bool endpoint_refresh;

    dynamic_hdr_response_headers_t(int format, std::string_view fallback_reason, bool endpoint_refresh = false):
        format_value(std::to_string(format)),
        fallback_value(fallback_reason),
        endpoint_refresh(endpoint_refresh) {
      format_item.option = const_cast<char *>("X-SS-Dynamic-HDR");
      format_item.content = format_value.data();
      if (!fallback_value.empty()) {
        fallback_item.option = const_cast<char *>("X-SS-Dynamic-HDR-Fallback");
        fallback_item.content = fallback_value.data();
        format_item.next = &fallback_item;
      }
    }

    void
    attach(OPTION_ITEM &head) {
      head.next = &format_item;
      if (endpoint_refresh) {
        endpoint_refresh_item.option = const_cast<char *>("X-SS-Endpoint-Auto-Refresh");
        endpoint_refresh_item.content = const_cast<char *>("1");
        (fallback_value.empty() ? format_item : fallback_item).next = &endpoint_refresh_item;
      }
    }
  };

  struct depth_response_headers_t {
    OPTION_ITEM depth {};
    OPTION_ITEM fallback {};

    void attach(OPTION_ITEM &head, video::depth::selection_t result) {
      if (!result.bits) return;
      depth.option = const_cast<char *>("X-SS-Video-Bit-Depth");
      depth.content = const_cast<char *>(result.bits == 10 ? "10" : "8");
      depth.next = head.next;
      head.next = &depth;
      if (result.fallback) {
        fallback.option = const_cast<char *>("X-SS-Video-Bit-Depth-Fallback");
        fallback.content = const_cast<char *>(result.fallback);
        fallback.next = depth.next;
        depth.next = &fallback;
      }
    }
  };

  struct mat_live_response_headers_t {
    std::string live_epoch, live_domain;
    OPTION_ITEM codec {}, carrier {}, clock {}, crypto {}, epoch {}, domain {};
    mat_live_response_headers_t(const launch_session_t &session) {
      if (session.mat_live_selected && session.mat_live) {
        live_epoch = std::to_string(session.mat_live->profile.epoch);
        live_domain = std::to_string(session.mat_live->profile.domain);
        codec.option = const_cast<char *>("X-SS-Audio-Codec");
        codec.content = const_cast<char *>(MAT_LIVE_NAME);
        carrier.option = const_cast<char *>("X-SS-Mat-Carrier");
        carrier.content = const_cast<char *>(MAT_CARRIER);
        clock.option = const_cast<char *>("X-SS-Mat-Clock");
        clock.content = const_cast<char *>(MAT_CLOCK);
        crypto.option = const_cast<char *>("X-SS-Mat-Live-Crypto");
        crypto.content = const_cast<char *>(MAT_LIVE_CRYPTO);
        epoch.option = const_cast<char *>("X-SS-Mat-Live-Epoch");
        epoch.content = live_epoch.data();
        domain.option = const_cast<char *>("X-SS-Mat-Live-Domain");
        domain.content = live_domain.data();
        codec.next = &carrier;
        carrier.next = &clock;
        clock.next = &crypto;
        crypto.next = &epoch;
        epoch.next = &domain;
        return;
      }
    }
    void
    attach(OPTION_ITEM &head) {
      if (!codec.option) return;
      auto tail = &head;
      while (tail->next) tail = tail->next;
      tail->next = &codec;
    }
  };

#ifdef _WIN32
  static void
  attach_direct_usb_video_header(OPTION_ITEM &head, OPTION_ITEM &video,
    const launch_session_t &session) {
    if (!session.direct_usb_video) return;
    video.option = const_cast<char *>("X-SS-USB-Video-Version");
    video.content = const_cast<char *>("1");
    auto tail = &head;
    while (tail->next) tail = tail->next;
    tail->next = &video;
  }
#endif

  void
  cmd_announce(rtsp_server_t *server, tcp::socket &sock, launch_session_t &session, msg_t &&req) {
    OPTION_ITEM option {};
#ifdef _WIN32
    OPTION_ITEM usb_video_option {};
#endif

    // I know these string literals will not be modified
    option.option = const_cast<char *>("CSeq");

    auto seqn_str = std::to_string(req->sequenceNumber);
    option.content = const_cast<char *>(seqn_str.c_str());

    std::string_view payload { req->payload, (size_t) req->payloadLength };

    // GameStream 的 DESCRIBE、SETUP、ANNOUNCE 和 PLAY 会使用不同连接，
    // 因此启动票据需要在握手期间保持可认领。重复 ANNOUNCE 只作为幂等重试，
    // 不能再次创建媒体会话。RTSP 命令由服务器 io_context 串行处理。
    if (session.stream_session_started) {
      if (payload == session.stream_announce_payload) {
        BOOST_LOG(debug) << "Ignoring duplicate ANNOUNCE for launch session "sv << session.id;
        dynamic_hdr_response_headers_t dynamic_hdr_headers(
          session.negotiated_dynamic_hdr_format,
          session.negotiated_dynamic_hdr_fallback, session.endpoint_auto_refresh);
        dynamic_hdr_headers.attach(option);
        depth_response_headers_t depth_headers;
        depth_headers.attach(option, session.negotiated_depth);
        mat_live_response_headers_t mat_headers(session);
        mat_headers.attach(option);
#ifdef _WIN32
        attach_direct_usb_video_header(option, usb_video_option, session);
#endif
        respond(sock, session, &option, 200, "OK", req->sequenceNumber, {});
      }
      else {
        BOOST_LOG(warning) << "Rejecting ANNOUNCE reconfiguration for active launch session "sv << session.id;
        respond(sock, session, &option, 455, "Method Not Valid in This State", req->sequenceNumber, {});
      }
      return;
    }

    auto live_lease_guard = util::fail_guard([&] { session.mat_live.reset(); });
    std::vector<std::string_view> lines;

    auto whitespace = [](char ch) {
      return ch == '\n' || ch == '\r';
    };

    {
      auto pos = std::begin(payload);
      auto begin = pos;
      while (pos != std::end(payload)) {
        if (whitespace(*pos++)) {
          lines.emplace_back(begin, pos - begin - 1);

          while (pos != std::end(payload) && whitespace(*pos)) {
            ++pos;
          }
          begin = pos;
        }
      }
      if (begin != std::end(payload)) lines.emplace_back(begin, std::end(payload) - begin);
    }

    std::string_view client;
    std::unordered_map<std::string_view, std::string_view> args;

    for (auto line : lines) {
      auto type = line.substr(0, 2);
      if (type == "s="sv) {
        client = line.substr(2);
      }
      else if (type == "a=") {
        auto pos = line.find(':');
        if (pos == std::string_view::npos || pos < 3) {
          respond(sock, session, &option, 400, "Bad Request", req->sequenceNumber, {});
          return;
        }

        auto name = line.substr(2, pos - 2);
        auto val = line.substr(pos + 1);

        if (!val.empty() && val.back() == ' ') {
          val = val.substr(0, val.size() - 1);
        }
        if ((name == "x-ml-general.endpointAutoRefreshVersion"sv || name == "x-ml-video.usbStreamVersion"sv) && args.contains(name)) {
          respond(sock, session, &option, 400, "Duplicate transport version", req->sequenceNumber, {});
          return;
        }
        auto [entry, inserted] = args.emplace(name, val);
        if (!inserted && (name == "x-ss-video[0].bitDepth" || name == "x-ml-audio.codec" || name.starts_with("x-ml-audio.mat-"))) {
          respond(sock, session, &option, 400, "Bad Request", req->sequenceNumber, {});
          return;
        }
      }
    }

    // Keep the attributes the client actually sent, before the defaults
    // below. Family rules rely on absence (a vanilla x-nv only SDP), so a
    // defaulted value must not look like client evidence.
    // SDP attribute lines: RFC 8866 section 8.2.4. The method is RFC 2326
    // section 10.3 (RTSP 1.0); RFC 7826 Appendix I.1 removes ANNOUNCE.
    // Record keys: client-family-rfc8866-sdp-20261103,
    // client-family-rfc2326-rtsp-20261103, client-family-rfc7826-rtsp2-20261103.
    client_family::observation_t family_observation;
    family_observation.now = client_family::unix_now();
    for (const auto &[name, value] : args) {
      client_family::add_sdp(family_observation, name, value);
    }

    // Initialize any omitted parameters to defaults
    args.try_emplace("x-nv-video[0].encoderCscMode"sv, "0"sv);
    args.try_emplace("x-nv-vqos[0].bitStreamFormat"sv, "0"sv);
    args.try_emplace("x-nv-video[0].dynamicRangeMode"sv, "0"sv);
    args.try_emplace("x-nv-aqos.packetDuration"sv, "5"sv);
    args.try_emplace("x-nv-general.useReliableUdp"sv, "1"sv);
    args.try_emplace("x-nv-vqos[0].fec.minRequiredFecPackets"sv, "0"sv);
    args.try_emplace("x-nv-general.featureFlags"sv, "135"sv);
    args.try_emplace("x-ml-general.featureFlags"sv, "0"sv);
    args.try_emplace("x-nv-vqos[0].qosTrafficType"sv, "5"sv);
    args.try_emplace("x-nv-aqos.qosTrafficType"sv, "4"sv);
    args.try_emplace("x-ml-video.configuredBitrateKbps"sv, "0"sv);
    args.try_emplace("x-ss-general.encryptionEnabled"sv, "0"sv);
    args.try_emplace("x-ss-video[0].chromaSamplingType"sv, "0"sv);
    args.try_emplace("x-ss-video[0].intraRefresh"sv, "0"sv);
    args.try_emplace("x-nv-video[0].clientRefreshRateX100"sv, "0"sv);  // NTSC framerate support (e.g., 5994 = 59.94fps)

    // Dynamic HDR negotiation (Sunshine extension, opt-in by client).
    // Deliberately NO try_emplace defaults here: an absent attribute must
    // reach the parser as absent. An explicit "0" opts out of all dynamic
    // formats; only a missing attribute can use legacy compatibility.

    // Audio codec selection (Sunshine extension, opt-in by client).
    // 0 = Opus (default, backward compatible)
    // 1 = AC3 passthrough
    // 2 = E-AC3 passthrough
    args.try_emplace("x-ml-audio.codec"sv, "opus"sv);
    args.try_emplace("x-ml-audio.bitrate"sv, "0"sv);

    // Decide before any depth negotiation can reserve a shared capture encoder.
    session.control_only = session.setup_control && !session.setup_video && !session.setup_audio;
    stream::config_t config;

    std::int64_t configuredBitrateKbps;
    int client_fec = video_fec::host_preference;
    config.audio.flags[audio::config_t::HOST_AUDIO] = session.host_audio || config::audio.host_audio;
    // Set inside the SDP parse below; consumed by the dynamic HDR selection.
    bool post_process_hdr_active = false;
    // Signal-preserving neural filter; declared unconditionally so the policy resolve
    // below compiles on every platform.
    bool post_process_nr_active = false;
    auto getArg = [&args](std::string_view key) {
      return util::from_view(args.at(key));
    };

    try {
      config.audio.channels = getArg("x-nv-audio.surround.numChannels"sv);
      config.audio.mask = getArg("x-nv-audio.surround.channelMask"sv);
      config.audio.packetDuration = getArg("x-nv-aqos.packetDuration"sv);
      config.audio.flags[audio::config_t::HIGH_QUALITY] = getArg("x-nv-audio.surround.AudioQuality"sv);

      // Parse Moonlight audio codec selection (string -> enum).
      // Unknown values fall back to Opus to preserve compatibility.
      {
        const auto &codecStr = args.at("x-ml-audio.codec"sv);
        bool has_mat_attributes = false;
        for (const auto &[key, value] : args)
          if (key.starts_with("x-ml-audio.mat-")) has_mat_attributes = true;
        if (codecStr != MAT_LIVE_NAME && has_mat_attributes) {
          respond(sock, session, &option, 415, "MAT attributes require explicit live MAT codec", req->sequenceNumber, {});
          return;
        }
        if (codecStr != MAT_LIVE_NAME) {
          session.mat_live.reset();
        }
        if (codecStr == MAT_LIVE_NAME) {
          for (const auto &[name, value] : args)
            if (name.starts_with("x-ml-audio.mat-") && !name.starts_with("x-ml-audio.mat-live")) {
              respond(sock, session, &option, 415, "Mixed live/diagnostic MAT attributes", req->sequenceNumber, {});
              return;
            }
          const auto value = [&args](std::string_view k) {
            auto it = args.find(k);
            return it == args.end() ? std::string {} : std::string(it->second);
          };
          const auto live_accepted = [&] {
            return spatial_transport::accept_live(session.mat_live.get(),
              value("x-ml-audio.mat-live"),
              value("x-ml-audio.mat-live-carrier"),
              value("x-ml-audio.mat-live-clock"),
              value("x-ml-audio.mat-live-crypto"),
              value("x-ml-audio.mat-live-epoch"),
              value("x-ml-audio.mat-live-domain"));
          };
          if (!session.setup_audio || !config::audio.stream || !live_accepted()) {
            session.mat_live.reset();
            respond(sock, session, &option, 415, "Native live MAT source/profile unavailable", req->sequenceNumber, {});
            return;
          }
          config.audio.codec = audio::CODEC_MAT_LIVE;
          config.audio.mat_live = session.mat_live;
          config.audio.packetDuration = 1;  // FEC transport tick; media PTS is in the authenticated envelope.
        }
        else if (codecStr.starts_with("mat-")) {
          respond(sock, session, &option, 415, "Unsupported MAT profile", req->sequenceNumber, {});
          return;
        }
        else if (codecStr == "ac3"sv) {
          config.audio.codec = audio::CODEC_AC3;
        }
        else if (codecStr == "eac3"sv) {
          config.audio.codec = audio::CODEC_EAC3;
        }
        else if (codecStr == "pcm"sv || codecStr == "pcm_s16"sv || codecStr == "s16"sv) {
          // Accept several spellings: "pcm" (legacy short form), "pcm_s16"
          // (matches the codec_e enum name on both client and server) and
          // "s16" (FFmpeg-style sample format hint). All map to the same
          // signed-16-bit interleaved LPCM passthrough.
          config.audio.codec = audio::CODEC_PCM_S16;
        }
        else {
          config.audio.codec = audio::CODEC_OPUS;
        }
        config.audio.bitrate = getArg("x-ml-audio.bitrate"sv);

        // AC3/E-AC3 uses a fixed 1536-sample (32 ms) frame at 48 kHz, override
        // whatever Opus packet duration the client requested for QoS purposes.
        if (config.audio.codec == audio::CODEC_AC3 || config.audio.codec == audio::CODEC_EAC3) {
          config.audio.packetDuration = 32;

          // Validate the request can actually be honored. AC3 maxes out at
          // 5.1 (6 channels), and the linked FFmpeg may have been built
          // without audio encoders. If we silently fell back to Opus here
          // the client would still expect AC3 bitstream and play garbage,
          // so reject the ANNOUNCE explicitly to force the client to retry
          // with a valid configuration.
          AVCodecID needed = (config.audio.codec == audio::CODEC_EAC3) ? AV_CODEC_ID_EAC3 : AV_CODEC_ID_AC3;
          const char *codecName = (config.audio.codec == audio::CODEC_EAC3) ? "E-AC3" : "AC3";
          if (config.audio.channels > 6) {
            BOOST_LOG(warning) << codecName << " passthrough rejected: "sv
                               << config.audio.channels << " channels exceeds 5.1 limit"sv;
            respond(sock, session, &option, 415, "UNSUPPORTED MEDIA TYPE", req->sequenceNumber, {});
            return;
          }
          if (avcodec_find_encoder(needed) == nullptr) {
            BOOST_LOG(warning) << codecName << " passthrough rejected: encoder not built into linked FFmpeg "sv
                               << "(rebuild build-deps with --enable-encoder=ac3,eac3)"sv;
            respond(sock, session, &option, 415, "UNSUPPORTED MEDIA TYPE", req->sequenceNumber, {});
            return;
          }
        }
        else if (config.audio.codec == audio::CODEC_PCM_S16) {
          // Force 5 ms framing: 48k * 5ms = 240 samples, 5.1ch * 16bit = 2880 B
          // (fits the 4 KB receiver buffer).
          config.audio.packetDuration = 5;
          if (config.audio.channels > 6) {
            BOOST_LOG(warning) << "PCM_S16 passthrough rejected: "sv
                               << config.audio.channels << " channels exceeds 5.1 limit"sv;
            respond(sock, session, &option, 415, "UNSUPPORTED MEDIA TYPE", req->sequenceNumber, {});
            return;
          }
        }
      }

      config.controlProtocolType = getArg("x-nv-general.useReliableUdp"sv);
      config.packetsize = getArg("x-nv-video[0].packetSize"sv);
      config.minRequiredFecPackets = getArg("x-nv-vqos[0].fec.minRequiredFecPackets"sv);
      config.mlFeatureFlags = getArg("x-ml-general.featureFlags"sv);
      // The client offers its DualSense extensions in x-ml-general.ds5Extensions. Without the
      // attribute the mask stays empty and neither new message is ever sent or accepted.
      if (const auto offered = args.find(ds5::control_extension::client_attribute); offered != args.end()) {
        config.ds5ExtensionMask = ds5::control_extension::parse_sdp_value(offered->second);
      }
      else {
        config.ds5ExtensionMask = 0;
      }
      if (auto refresh = args.find("x-ml-general.endpointAutoRefreshVersion"sv); refresh != args.end()) {
        if (refresh->second != "1" || !session.rtsp_cipher || config.controlProtocolType != 13 ||
            (config.mlFeatureFlags & (ML_FF_SESSION_ID_V1 | ML_FF_ENDPOINT_AUTO_REFRESH)) !=
              (ML_FF_SESSION_ID_V1 | ML_FF_ENDPOINT_AUTO_REFRESH)) {
          respond(sock, session, &option, 400, "Invalid endpoint refresh negotiation", req->sequenceNumber, {});
          return;
        }
        config.endpoint_auto_refresh = true;
      }
      BOOST_LOG(debug) << "Moonlight feature flags: 0x" << std::hex << config.mlFeatureFlags
                       << std::dec << ", remote_text_context="
                       << ((config.mlFeatureFlags & ML_FF_REMOTE_TEXT_CONTEXT) != 0);
      // Keep the same DSCP policy for the initial sockets and any subsequent endpoint refresh.
      config.audio_dscp = config::stream.use_dscp(getArg("x-nv-aqos.qosTrafficType"sv));
      config.video_dscp = config::stream.use_dscp(getArg("x-nv-vqos[0].qosTrafficType"sv));
      config.encryptionFlagsEnabled = getArg("x-ss-general.encryptionEnabled"sv);
      const auto ccfb = args.find(CCFB_CLIENT_ATTRIBUTE);
      config.video_ccfb = supports_video_ccfb(session) && session.setup_video && config.controlProtocolType == 13 &&
                          (config.encryptionFlagsEnabled & SS_ENC_CONTROL_V2) &&
                          ccfb != args.end() && ccfb->second == "1";
      const auto fec_summary = args.find("x-ml-video.fecSummaryVersion"sv);
      config.fec_feedback = fec_summary != args.end() && fec_summary->second == "1" && config.controlProtocolType == 13;
      if (const auto requested = args.find("x-ml-video.fecPercentage"sv); requested != args.end()) {
        const auto value = video_fec::parse_preference(requested->second);
        if (!value || !config.fec_feedback) {
          respond(sock, session, &option, 400, "Invalid FEC preference", req->sequenceNumber, {});
          return;
        }
        client_fec = *value;
      }

      // Legacy clients use nvFeatureFlags to indicate support for audio encryption
      if (getArg("x-nv-general.featureFlags"sv) & 0x20) {
        config.encryptionFlagsEnabled |= SS_ENC_AUDIO;
      }

      auto &monitor = config.monitor;
      monitor.height = getArg("x-nv-video[0].clientViewportHt"sv);
      monitor.width = getArg("x-nv-video[0].clientViewportWd"sv);
      BOOST_LOG(info) << "Client requested stream resolution (clientViewport): " << monitor.width << "x" << monitor.height;
      monitor.framerate = getArg("x-nv-video[0].maxFPS"sv);
      if (const auto usable = streaming::usable_client_framerate(monitor.framerate); usable != monitor.framerate) {
        // the capture pacing divides by this rate: a client that announces 0 would crash the host at its first frame
        BOOST_LOG(warning) << "Client announced an unusable frame rate ("sv << monitor.framerate << "), streaming at "sv << usable << " fps"sv;
        monitor.framerate = usable;
      }
      monitor.bitrate = getArg("x-nv-vqos[0].bw.maximumBitrateKbps"sv);
      monitor.slicesPerFrame = getArg("x-nv-video[0].videoEncoderSlicesPerFrame"sv);
      monitor.numRefFrames = getArg("x-nv-video[0].maxNumReferenceFrames"sv);
      monitor.encoderCscMode = getArg("x-nv-video[0].encoderCscMode"sv);
      monitor.videoFormat = getArg("x-nv-vqos[0].bitStreamFormat"sv);
      monitor.dynamicRange = getArg("x-nv-video[0].dynamicRangeMode"sv);
      monitor.chromaSamplingType = getArg("x-ss-video[0].chromaSamplingType"sv);
      session.negotiated_depth = {};
      if (auto depth = args.find("x-ss-video[0].bitDepth"sv); depth != args.end()) {
        if ((depth->second != "8"sv && depth->second != "10"sv) || monitor.dynamicRange != 0 ||
            pyrowave::is_experimental_video_format(static_cast<std::uint32_t>(monitor.videoFormat))) {
          respond(sock, session, &option, 400, "Invalid SDR bit depth request", req->sequenceNumber, {});
          return;
        }
        session.negotiated_depth = session.select_depth(depth->second, monitor.videoFormat,
          monitor.chromaSamplingType, [&] { return video::reserve_sdr10_encoder(monitor); });
        monitor.bitDepth = session.negotiated_depth.bits;
      }
      if (pyrowave::is_experimental_video_format(static_cast<std::uint32_t>(monitor.videoFormat))) {
        const auto requested_color_space = monitor.encoderCscMode >> 1;
        const auto requested_range = (monitor.encoderCscMode & 0x1) != 0 ? "full"sv : "limited"sv;
        const auto requested_color_space_name = requested_color_space == 1 ? "BT.709"sv :
                                                requested_color_space == 2 ? "BT.2020"sv :
                                                                             "unknown"sv;
        const auto requested_range_name = requested_color_space == 1 || requested_color_space == 2 ? requested_range : "invalid"sv;
        const auto requested_dynamic_range_name = monitor.dynamicRange == 0 ? "SDR"sv :
                                                  monitor.dynamicRange == 1 ? "HDR10/PQ"sv :
                                                  monitor.dynamicRange == 2 ? "HLG"sv :
                                                                              "unknown"sv;
        const auto requested_bit_depth = monitor.dynamicRange == 0                              ? 8 :
                                         monitor.dynamicRange == 1 || monitor.dynamicRange == 2 ? 10 :
                                                                                                  0;
        BOOST_LOG(info) << "PyroWave client color request: dynamicRange="
                        << requested_dynamic_range_name
                        << ", colorspace=" << requested_color_space_name
                        << ", range=" << requested_range_name
                        << ", bitDepth=" << requested_bit_depth
                        << ", chroma=" << (monitor.chromaSamplingType == 0 ? "4:2:0"sv : "4:4:4"sv)
                        << ", encoderCscMode=" << monitor.encoderCscMode;
      }
      if (pyrowave::is_experimental_video_format(static_cast<std::uint32_t>(monitor.videoFormat)) &&
          (!pyrowave::is_server_video_format_available(static_cast<std::uint32_t>(monitor.videoFormat)) ||
            !pyrowave::is_server_runtime_available())) {
        BOOST_LOG(warning) << "Rejecting experimental PyroWave video format: server encoder is not available"sv;
        respond(sock, session, &option, 415, "UNSUPPORTED MEDIA TYPE", req->sequenceNumber, {});
        return;
      }
      if (pyrowave::is_experimental_video_format(static_cast<std::uint32_t>(monitor.videoFormat))) {
        const auto is_bt709 = (monitor.encoderCscMode >> 1) == 1;
        const auto is_bt2020 = (monitor.encoderCscMode >> 1) == 2;
        const auto color_range = monitor.encoderCscMode & 0x1;
        const auto is_full_range = color_range == 1;
        const auto is_limited_range = color_range == 0;
        const auto is_sdr = monitor.dynamicRange == 0;
        const auto is_hdr10 = monitor.dynamicRange == 1;
        const auto is_hlg = monitor.dynamicRange == 2;
        if ((!is_sdr && !is_hdr10 && !is_hlg) || monitor.chromaSamplingType != 0 ||
            (is_sdr && !is_bt709) || ((is_hdr10 || is_hlg) && !is_bt2020) ||
            (!is_full_range && !is_limited_range)) {
          BOOST_LOG(warning) << "Rejecting experimental PyroWave video format: SDR BT.709 or static HDR10/HLG BT.2020 4:2:0 with a valid color range is required"sv;
          respond(sock, session, &option, 415, "UNSUPPORTED MEDIA TYPE", req->sequenceNumber, {});
          return;
        }
        const auto parse_pyrowave_u32 = [&args](std::string_view key) -> std::optional<std::uint32_t> {
          const auto entry = args.find(key);
          if (entry == args.end() || entry->second.empty()) {
            return std::nullopt;
          }
          std::uint32_t value = 0;
          const auto begin = entry->second.data();
          const auto end = begin + entry->second.size();
          const auto parsed = std::from_chars(begin, end, value);
          if (parsed.ec != std::errc {} || parsed.ptr != end) {
            return std::nullopt;
          }
          return value;
        };
        const auto parse_pyrowave_u16 = [&parse_pyrowave_u32](std::string_view key) -> std::optional<std::uint16_t> {
          const auto value = parse_pyrowave_u32(key);
          if (!value || *value > std::numeric_limits<std::uint16_t>::max()) {
            return std::nullopt;
          }
          return static_cast<std::uint16_t>(*value);
        };
        const auto protocol_version = parse_pyrowave_u16("x-ml-pyrowave.protocolVersion"sv);
        const auto bitstream_version = parse_pyrowave_u16("x-ml-pyrowave.bitstreamVersion"sv);
        const auto payload_version = parse_pyrowave_u16("x-ml-pyrowave.payloadVersion"sv);
        const auto capability_flags = parse_pyrowave_u32("x-ml-pyrowave.capabilityFlags"sv);
        const auto max_packet_size = parse_pyrowave_u32("x-ml-pyrowave.maxPacketSize"sv);
        const auto range_capability = is_full_range ? LI_PYROWAVE_CAPABILITY_YUV_FULL_RANGE : LI_PYROWAVE_CAPABILITY_YUV_LIMITED_RANGE;
        const auto required_capabilities =
          (monitor.dynamicRange == 1  ? LI_PYROWAVE_REQUIRED_HDR10_BASE_CAPABILITIES :
            monitor.dynamicRange == 2 ? LI_PYROWAVE_REQUIRED_HLG_BASE_CAPABILITIES :
                                        LI_PYROWAVE_REQUIRED_SDR_BASE_CAPABILITIES) |
          range_capability;
        LI_PYROWAVE_CAPABILITIES server_capabilities {
          .protocolVersion = LI_PYROWAVE_PROTOCOL_VERSION,
          .bitstreamVersion = LI_PYROWAVE_BITSTREAM_VERSION,
          .payloadVersion = LI_PYROWAVE_PAYLOAD_VERSION,
          .reserved = 0,
          .capabilityFlags = required_capabilities | LI_PYROWAVE_CAPABILITY_DYNAMIC_HDR_MAPPING,
          .maxPacketSize = LI_PYROWAVE_MAX_PACKET_SIZE,
        };
        LI_PYROWAVE_CAPABILITIES client_capabilities {
          .protocolVersion = protocol_version.value_or(0),
          .bitstreamVersion = bitstream_version.value_or(0),
          .payloadVersion = payload_version.value_or(0),
          .reserved = 0,
          .capabilityFlags = capability_flags.value_or(0),
          .maxPacketSize = max_packet_size.value_or(0),
        };
        LI_PYROWAVE_CAPABILITIES negotiated_capabilities {};
        if (!protocol_version || !bitstream_version || !payload_version || !capability_flags ||
            !max_packet_size || LiPyrowaveNegotiate(&server_capabilities, &client_capabilities, required_capabilities, &negotiated_capabilities) != LI_PYROWAVE_NEGOTIATION_OK) {
          BOOST_LOG(warning) << "Rejecting experimental PyroWave video format: client capability contract is incompatible"sv;
          respond(sock, session, &option, 415, "UNSUPPORTED MEDIA TYPE", req->sequenceNumber, {});
          return;
        }
        monitor.pyrowave_dynamic_hdr_mapping =
          (negotiated_capabilities.capabilityFlags & LI_PYROWAVE_CAPABILITY_DYNAMIC_HDR_MAPPING) != 0;

        // The encoder and outer RTP broadcaster must use the same reduced
        // boundary; clamping only the inner packetizer would break alignment.
        config.packetsize = pyrowave::limit_rtp_packet_size(
          config.packetsize, negotiated_capabilities.maxPacketSize);
        if (config.packetsize == 0) {
          BOOST_LOG(warning) << "Rejecting PyroWave video format: negotiated packet size is too small"sv;
          respond(sock, session, &option, 415, "UNSUPPORTED MEDIA TYPE", req->sequenceNumber, {});
          return;
        }
      }
#ifdef _WIN32
      // The TrueHDR output and synthetic metadata are defined for PQ. HLG keeps
      // the original capture path so the encoded pixels and wire signal agree.
      post_process_hdr_active = session.synthetic_hdr.enabled && session.hdr_backend && monitor.dynamicRange == 1;
      if (!post_process_hdr_active) session.hdr_backend.reset();
      if (session.synthetic_hdr.enabled && monitor.dynamicRange == 2) {
        BOOST_LOG(warning) << "RTX HDR requires PQ (dynamicRangeMode=1); ignoring it for this HLG session"sv;
      }
      if (post_process_hdr_active) {
        monitor.pre_encode_filter = platf::pre_encode_filter_e::external_sdr_to_hdr;
        monitor.pre_encode_filter_config = {
          .contrast = static_cast<float>(session.synthetic_hdr.contrast),
          .saturation = static_cast<float>(session.synthetic_hdr.saturation),
          .middle_gray_nits = static_cast<float>(session.synthetic_hdr.middle_gray),
          .peak_nits = static_cast<float>(session.synthetic_hdr.peak_nits),
        };
        monitor.enhancement_backend = session.hdr_backend;
      }
      // NR preserves the captured SDR or native HDR signal. Synthetic RTX HDR
      // owns the single filter slot when selected; do not overwrite its policy.
      post_process_nr_active = !post_process_hdr_active && session.dlssnr_params.enabled &&
                               static_cast<bool>(session.dlssnr_backend);
      if (!post_process_nr_active) session.dlssnr_backend.reset();
      // Keep remembered controls available when NR starts disabled and is
      // enabled later through the live overlay.
      if (post_process_nr_active) {
        monitor.pre_encode_filter = platf::pre_encode_filter_e::external_neural_enhancement;
        monitor.enhancement_backend = session.dlssnr_backend;
      }
      monitor.nr_app_allowed = session.dlssnr_params.enabled;
      auto &nr_config = monitor.pre_encode_filter_config;
      nr_config.nr_scale_percent = session.dlssnr_scale_percent;
      nr_config.nr_intensity = session.dlssnr_params.intensity;
      nr_config.nr_local_tone_strength = session.dlssnr_params.local_tone_strength;
      nr_config.nr_local_structure_strength = session.dlssnr_params.local_structure_strength;
      nr_config.nr_skin_structure_strength = session.dlssnr_params.skin_structure_strength;
      nr_config.nr_style = session.dlssnr_params.style;
      nr_config.nr_motion_quality = session.dlssnr_params.motion_quality;
      nr_config.nr_auto_mask = session.dlssnr_params.auto_mask;
      nr_config.nr_ui_correction = session.dlssnr_params.ui_correction;
#endif
      if (pyrowave::is_experimental_video_format(static_cast<std::uint32_t>(monitor.videoFormat)) &&
          monitor.dynamicRange == 0 && post_process_hdr_active) {
        BOOST_LOG(warning) << "Rejecting experimental PyroWave video format: RTX HDR requires an HDR10/PQ session"sv;
        respond(sock, session, &option, 415, "UNSUPPORTED MEDIA TYPE", req->sequenceNumber, {});
        return;
      }
      monitor.frame_pipeline_policy =
        monitor.resolve_pipeline(post_process_hdr_active, post_process_nr_active);
      monitor.frame_pipeline_policy_resolved = true;
#ifdef _WIN32
      // Publish the resolved policy on the launch session so display
      // preparation consumes the same decision as the capture/encode side
      // instead of re-deriving it from raw flags.
      session.frame_pipeline_policy = monitor.frame_pipeline_policy;
      session.frame_pipeline_policy_resolved = true;
#endif
      monitor.enableIntraRefresh = getArg("x-ss-video[0].intraRefresh"sv);
      monitor.hdr_capabilities = session.hdr_capabilities;

      int clientRefreshRateX100 = getArg("x-nv-video[0].clientRefreshRateX100"sv);

      // The fractional refresh (the client's display rate times 100) may only refine the effective rate,
      // never exceed it: the fallback and the cap that replaced an unusable maxFPS bind this path too,
      // or capture pacing and the encoder would run above the rate the announcement allows.
      const auto frame_rate = streaming::effective_frame_rate(clientRefreshRateX100, monitor.framerate);
      monitor.frameRateNum = frame_rate.num;
      monitor.frameRateDen = frame_rate.den;

      BOOST_LOG(info) << "Client framerate: " << monitor.get_effective_framerate() << " fps ("
                      << monitor.frameRateNum << "/" << monitor.frameRateDen << ")";

      configuredBitrateKbps = getArg("x-ml-video.configuredBitrateKbps"sv);

      // Set display_name from session environment or use global configuration
      if (auto it = session.env.find("SUNSHINE_CLIENT_DISPLAY_NAME"); it != session.env.end()) {
        monitor.display_name = it->to_string();
        BOOST_LOG(info) << "Session using specified display: " << monitor.display_name;
      }
      else {
        monitor.display_name = config::video.output_name;
      }
    }
    catch (std::out_of_range &) {
      respond(sock, session, &option, 400, "BAD REQUEST", req->sequenceNumber, {});
      return;
    }

    // When using stereo audio, the audio quality is (strangely) indicated by whether the Host field
    // in the RTSP message matches a local interface's IP address. Fortunately, Moonlight always sends
    // 0.0.0.0 when it wants low quality, so it is easy to check without enumerating interfaces.
    if (config.audio.channels == 2) {
      for (auto option = req->options; option != nullptr; option = option->next) {
        if ("Host"sv == option->option) {
          std::string_view content { option->content };
          BOOST_LOG(debug) << "Found Host: "sv << content;
          config.audio.flags[audio::config_t::HIGH_QUALITY] = (content.find("0.0.0.0"sv) == std::string::npos);
        }
      }
    }
    else if (!session.surround_params.empty()) {
      config.audio.flags[audio::config_t::CUSTOM_SURROUND_PARAMS] =
        parse_surround_params(session.surround_params, config.audio.channels, config.audio.customStreamParams);
    }

    if (config.audio.channels == 12 && !config.audio.flags[audio::config_t::CUSTOM_SURROUND_PARAMS]) {
      config.audio.customStreamParams.channelCount = 12;
      config.audio.customStreamParams.streams = 8;
      config.audio.customStreamParams.coupledStreams = 4;
      std::copy_n(std::begin(platf::speaker::map_surround714), 12, std::begin(config.audio.customStreamParams.mapping));
      config.audio.flags[audio::config_t::CUSTOM_SURROUND_PARAMS] = true;
    }
    if (session.continuous_audio) {
      BOOST_LOG(info) << "Client requested continuous audio"sv;
      config.audio.flags[audio::config_t::CONTINUOUS_AUDIO] = true;
    }

    // Resolve the session's protection once. PyroWave owns its separate parity;
    // legacy clients without a total request retain their initial encoder target.
    const bool legacy_rs = config.monitor.videoFormat != LI_PYROWAVE_VIDEO_FORMAT;
    const auto host_fec = config::stream.fec_percentage;
    const auto host_automatic = config::stream.fec_auto;
    if (legacy_rs) {
      config.fec_control = std::make_shared<video_fec::controller_t>();
      config.fec_control->initialize(host_fec, host_automatic, config::stream.fec_auto_max_percentage);
      if (client_fec >= video_fec::automatic_preference) {
        config.fec_control->set_mode(client_fec == video_fec::automatic_preference ?
                                       video_fec::mode_e::automatic :
                                       video_fec::mode_e::fixed,
          std::max(0, client_fec));
      }
    }
    const unsigned initial_fec = !legacy_rs      ? 0 :
                                 client_fec >= 0 ? client_fec :
                                                   host_fec;
    const bool automatic_fec = legacy_rs && client_fec < 0 &&
                               (client_fec == video_fec::automatic_preference || host_automatic);
    const bool has_total_request = configuredBitrateKbps > 0;
    const auto total_request = has_total_request ? configuredBitrateKbps :
                                                   streaming::total_bitrate(config.monitor.bitrate, initial_fec);
    const auto audio_reserve = has_total_request ?
                                 (config.audio.flags[audio::config_t::HIGH_QUALITY] ? 256 : 96) * config.audio.channels :
                                 0;
    config.monitor.bitrate_budget = std::make_shared<streaming::bitrate_budget_t>(
      static_cast<int>(std::min<std::int64_t>(total_request, std::numeric_limits<int>::max())),
      config::host_max_bitrate_kbps(), audio_reserve, has_total_request ? 500 : 0,
      initial_fec, automatic_fec);
    config.monitor.bitrate = config.monitor.bitrate_budget->applied().encoder_kbps;
    BOOST_LOG(debug) << "Session bitrate budget: " << config.monitor.bitrate_budget->total()
                     << " Kbps, encoder: " << config.monitor.bitrate << " Kbps, FEC: " << initial_fec << '%';

    if (config.monitor.videoFormat == 1 && video::active_hevc_mode == 1) {
      BOOST_LOG(warning) << "HEVC is disabled, yet the client requested HEVC"sv;

      respond(sock, session, &option, 400, "BAD REQUEST", req->sequenceNumber, {});
      return;
    }

    if (config.monitor.videoFormat == 2 && video::active_av1_mode == 1) {
      BOOST_LOG(warning) << "AV1 is disabled, yet the client requested AV1"sv;

      respond(sock, session, &option, 400, "BAD REQUEST", req->sequenceNumber, {});
      return;
    }

    if (!session.control_only &&
        !pyrowave::is_experimental_video_format(static_cast<std::uint32_t>(config.monitor.videoFormat)) &&
        !video::reserve_capture_encoder(config.monitor)) {
      BOOST_LOG(warning) << "Capture encoder cannot serve requested video format " << config.monitor.videoFormat;
      respond(sock, session, &option, 415, "UNSUPPORTED MEDIA TYPE", req->sequenceNumber, {});
      return;
    }

    // One-shot dynamic HDR selection (docs/dolby_vision_profile81.md §4). The
    // client's report arrived with this ANNOUNCE; the verdict rides back in
    // the response headers and config.monitor carries it to the encode path.
    const auto find_arg = [&args](std::string_view key) -> std::optional<std::string_view> {
      const auto entry = args.find(key);
      if (entry == args.end()) {
        return std::nullopt;
      }
      return entry->second;
    };
    const auto dynamic_hdr_request = hdr::parse_dynamic_hdr_request(
      find_arg("x-ss-video[0].dynamicHdrCaps"sv),
      find_arg("x-ss-video[0].dolbyVisionDirectSurface"sv),
      find_arg("x-ss-video[0].dynamicHdrPreference"sv));
    const hdr::dynamic_hdr_selection_t dynamic_hdr_selection = hdr::select_dynamic_hdr(
      dynamic_hdr_request,
      {
        .luminance_analysis_enabled = config::video.hdr_luminance_analysis != "off",
        .encoder_caps = video::dynamic_hdr_encoder_caps(config.monitor),
        .video_format = config.monitor.videoFormat,
        .dynamic_range_mode = config.monitor.dynamicRange,
        .synthetic_hdr_enabled = session.synthetic_hdr.enabled,
        .pyrowave_dynamic_hdr_mapping = config.monitor.pyrowave_dynamic_hdr_mapping,
      });
    config.monitor.dynamic_hdr_format = hdr::to_wire(dynamic_hdr_selection.format);
    config.monitor.dynamic_hdr_additional_payloads = dynamic_hdr_selection.additional_payloads;
    session.negotiated_dynamic_hdr_format = config.monitor.dynamic_hdr_format;
    session.negotiated_dynamic_hdr_fallback =
      dynamic_hdr_selection.fallback_reason != hdr::dynamic_hdr_fallback_e::none ? std::string(hdr::to_string(dynamic_hdr_selection.fallback_reason)) : std::string {};
    if (pyrowave::is_experimental_video_format(static_cast<std::uint32_t>(config.monitor.videoFormat)) &&
        dynamic_hdr_request.caps_mask != 0 &&
        dynamic_hdr_request.preference != hdr::dynamic_hdr_preference_e::hdr10_only &&
        dynamic_hdr_selection.format == hdr::dynamic_hdr_format_e::none) {
      BOOST_LOG(warning) << "Rejecting PyroWave dynamic HDR request: "sv
                         << (config::video.hdr_luminance_analysis == "off" ?
                              "HDR luminance analysis is disabled"sv :
                              "frame metadata mapping contract is unavailable"sv);
      respond(sock, session, &option, 415, "UNSUPPORTED MEDIA TYPE", req->sequenceNumber, {});
      return;
    }
    if (dynamic_hdr_selection.dolby_vision_active()) {
      BOOST_LOG(info) << "Dynamic HDR negotiated: "sv << hdr::to_string(dynamic_hdr_selection.format);
    }
    else if (dynamic_hdr_selection.fallback_reason != hdr::dynamic_hdr_fallback_e::none) {
      BOOST_LOG(info) << "Dynamic HDR negotiated: "sv << hdr::to_string(dynamic_hdr_selection.format)
                      << " (dolby vision fallback: "sv
                      << hdr::to_string(dynamic_hdr_selection.fallback_reason) << ')';
    }

    if (session.control_only) {
      BOOST_LOG(info) << "Control-only session detected: client "sv << logging::quoted_name(session.client_name) << " will only provide input control"sv;
    }

#ifdef _WIN32
    const auto usb_video = args.find("x-ml-video.usbStreamVersion"sv);
    if (session.direct_usb_video || usb_video != args.end()) {
      // videoBroadcastThread drops every frame above stream::max_encodable_frame_bytes(packetsize), and
      // the regular path leaves that ceiling to the client's packet size. Direct USB holds it to the
      // ceiling of the smallest packet size Moonlight clients negotiate (1024 bytes, moonlight-common-c's
      // remote IPv4 cap), so a smaller request is refused here instead of dropping frames once the
      // session runs.
      constexpr int moonlight_min_packetsize = 1024;
      const auto usb_min_frame_bytes = stream::max_encodable_frame_bytes(moonlight_min_packetsize);
      const bool usb_packet_size_ok = config.packetsize <= 65000 &&
                                      stream::max_encodable_frame_bytes(config.packetsize) >= usb_min_frame_bytes;
      if (!usb_packet_size_ok) {
        BOOST_LOG(warning) << "Rejecting direct USB video: packet size "sv << config.packetsize
                           << " cannot carry a "sv << usb_min_frame_bytes << "-byte frame"sv;
      }
      if (!session.direct_usb_video || !session.direct_usb_video->active() || usb_video == args.end() ||
          usb_video->second != "1" || !session.setup_video || session.control_only ||
          !usb_packet_size_ok) {
        respond(sock, session, &option, 461, "Direct USB Video Unavailable", req->sequenceNumber, {});
        return;
      }
    }
#endif

    // Check that any required encryption is enabled
    // 对于仅控制流会话，跳过视频/音频加密检查
    if (!session.control_only) {
      auto encryption_mode = net::encryption_mode_for_address(sock.remote_endpoint().address());
      if (encryption_mode == config::ENCRYPTION_MODE_MANDATORY &&
          (config.encryptionFlagsEnabled & (SS_ENC_VIDEO | SS_ENC_AUDIO)) != (SS_ENC_VIDEO | SS_ENC_AUDIO)) {
        BOOST_LOG(error) << "Rejecting client that cannot comply with mandatory encryption requirement"sv;

        respond(sock, session, &option, 403, "Forbidden", req->sequenceNumber, {});
        return;
      }
    }

    if (!session.client_cert_uuid.empty() && !nvhttp::is_client_enabled(session.client_cert_uuid)) {
      respond(sock, session, &option, 403, "Client disabled or unpaired", req->sequenceNumber, {});
      return;
    }
    if (session.privacy_lease && !session.privacy_lease->load()) {
      respond(sock, session, &option, 503, "Privacy screen unavailable", req->sequenceNumber, {});
      return;
    }
    if (!session.control_only && telemetry::usage_enabled()) {
      // Avoid waiting for a core restart or holding the app resume lock during adapter discovery.
      try {
        const auto peer = sock.remote_endpoint().address();
        const auto local = sock.local_endpoint().address();
#ifdef _WIN32
        if (session.direct_usb_video) {
          config.network_path = telemetry::remote::path_e::usb;
        } else
#endif
        {
          std::unique_lock lock(remote_connect::paired_enrollment_mutex(), std::try_to_lock);
          if (lock) {
            const auto tunnel = remote_connect::tunnel_scope();
            lock.unlock();
            const auto source = remote_connect::lan_access::classify(local, peer, tunnel);
            config.network_path = remote_connect::stream_path(source, net::from_address(peer.to_string()) == net::WAN);
          }
        }
      } catch (...) {
        // Leave the path unknown. Statistics must not reject a session.
      }
    }
    std::string announce_payload { payload };
    // Allocate without starting any threads. A rejected resume must never
    // create (and then synchronously tear down) a broadcaster.
    auto stream_session = stream::session::alloc(config, session);
    auto lifecycle = proc::proc.lock_resume_instance(session);
    if (const auto error = lifecycle.error()) {
      // A busy instance can be retried. An obsolete ticket must not be
      // returned to the pending queue when the last RTSP socket closes.
      if (lifecycle.status == proc::proc_t::resume_guard_t::status_e::stale) {
        session.display_request_alive->store(false);
        if (session.owns_resume_display) display_device::session_t::get().defer_restore(session.app_instance);
        server->session_clear(session.id);
        restore_deferred_display_state_async();
      }
      respond(sock, session, &option, 409, error, req->sequenceNumber, {});
      return;
    }
    const auto broadcast = stream::session::acquire_broadcast(*stream_session, session.require_same_instance);
    if (broadcast != stream::session::broadcast_result_e::ready) {
      if (lifecycle.lock) lifecycle.lock.unlock();
      const bool busy = broadcast == stream::session::broadcast_result_e::busy;
      respond(sock, session, &option, busy ? 409 : 500, busy ? "Broadcast busy" : "Internal Server Error", req->sequenceNumber, {});
      return;
    }
    server->insert(stream_session);

    const auto start_result = stream::session::start(*stream_session, sock.remote_endpoint().address().to_string());
    if (lifecycle.lock) lifecycle.lock.unlock();
    if (start_result) {
      BOOST_LOG(error) << "Failed to start a streaming session"sv;

      server->remove(stream_session);
      respond(sock, session, &option, 500, "Internal Server Error", req->sequenceNumber, {});
      return;
    }

    live_lease_guard.disable();
    session.stream_announce_payload = std::move(announce_payload);
    session.endpoint_auto_refresh = config.endpoint_auto_refresh;
    session.stream_session_started = true;
    session.mat_live_selected = config.audio.codec == audio::CODEC_MAT_LIVE;
    if (session.mat_live_selected) BOOST_LOG(info) << "Native live MAT negotiated: AEAD counter64; no finite replay";
    session.nvidia_vsync_lease.reset();
    session.touch_keyboard_lease.reset();
    session.privacy_lease.reset();

    if (!session.client_cert_uuid.empty()) {
      family_observation.now = client_family::unix_now();
      nvhttp::observe_client_family(session.client_cert_uuid, family_observation);
    }

    dynamic_hdr_response_headers_t dynamic_hdr_headers(
      session.negotiated_dynamic_hdr_format,
      session.negotiated_dynamic_hdr_fallback, session.endpoint_auto_refresh);
    dynamic_hdr_headers.attach(option);
    depth_response_headers_t depth_headers;
    depth_headers.attach(option, session.negotiated_depth);
    mat_live_response_headers_t mat_headers(session);
    mat_headers.attach(option);
#ifdef _WIN32
    attach_direct_usb_video_header(option, usb_video_option, session);
#endif

    respond(sock, session, &option, 200, "OK", req->sequenceNumber, {});
  }

  void
  cmd_play(rtsp_server_t *server, tcp::socket &sock, launch_session_t &session, msg_t &&req) {
    OPTION_ITEM option {};

    // I know these string literals will not be modified
    option.option = const_cast<char *>("CSeq");

    auto seqn_str = std::to_string(req->sequenceNumber);
    option.content = const_cast<char *>(seqn_str.c_str());

    respond(sock, session, &option, 200, "OK", req->sequenceNumber, {});
  }

  void
  start() {
    auto shutdown_event = mail::man->event<bool>(mail::shutdown);

    server.map("OPTIONS"sv, &cmd_option);
    server.map("DESCRIBE"sv, &cmd_describe);
    server.map("SETUP"sv, &cmd_setup);
    server.map("ANNOUNCE"sv, &cmd_announce);
    server.map("PLAY"sv, &cmd_play);

    boost::system::error_code ec;
    const auto port = net::map_port(rtsp_stream::RTSP_SETUP_PORT);
    if (server.bind(net::af_from_enum_string(config::sunshine.address_family), port, ec)) {
      BOOST_LOG(fatal) << "Couldn't bind RTSP server to port ["sv << port << "], " << ec.message();
      lifetime::required_listener_failed(port, ec);

      return;
    }

    std::thread rtsp_thread { [&shutdown_event] {
      auto broadcast_shutdown_event = mail::man->event<bool>(mail::broadcast_shutdown);

      while (!shutdown_event->peek()) {
        server.iterate();

        if (broadcast_shutdown_event->peek()) {
          server.clear();
        }
        else {
          // cleanup all stopped sessions
          server.clear(false);
        }
      }

      server.close();
    } };

    // Wait for shutdown
    shutdown_event->view();

    // Stop the server and join the server thread
    server.stop();
    rtsp_thread.join();
  }

  void
  print_msg(PRTSP_MESSAGE msg) {
    std::string_view type = msg->type == TYPE_RESPONSE ? "RESPONSE"sv : "REQUEST"sv;

    std::string_view payload { msg->payload, (size_t) msg->payloadLength };
    std::string_view protocol { msg->protocol };
    auto seqnm = msg->sequenceNumber;
    std::string_view messageBuffer { msg->messageBuffer };

    std::ostringstream log_stream;
    log_stream << "type ["sv << type << "], sequence number ["sv << seqnm << "], protocol :: "sv << protocol << ", payload :: "sv << payload;

    if (msg->type == TYPE_RESPONSE) {
      auto &resp = msg->message.response;

      auto statuscode = resp.statusCode;
      std::string_view status { resp.statusString };

      log_stream << "statuscode :: "sv << statuscode << ", status :: "sv << status;
    }
    else {
      auto &req = msg->message.request;

      std::string_view command { req.command };
      std::string_view target { req.target };

      log_stream << "command :: "sv << command << ", target :: "sv << target;
    }

    for (auto option = msg->options; option != nullptr; option = option->next) {
      std::string_view content { option->content };
      std::string_view name { option->option };

      log_stream << name << " :: "sv << content;
    }

    log_stream << std::endl
               << "---Begin MessageBuffer---"sv << std::endl
               << messageBuffer << std::endl
               << "---End MessageBuffer---"sv;
    BOOST_LOG(debug) << log_stream.str();
  }
}  // namespace rtsp_stream
