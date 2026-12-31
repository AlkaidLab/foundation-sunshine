#include "connector_status.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <utility>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/write.hpp>

#ifdef _WIN32
  #include <iphlpapi.h>
#endif

#include "peer_url.h"
#include "src/logging_severity.h"

namespace remote_connect::connector_status {
  namespace {
    // EasyTier tunnel framing and RpcPacket values this reader depends on.
    constexpr std::size_t peer_manager_header_bytes = 16;
    constexpr std::size_t max_frame_bytes = 8192;
    constexpr std::size_t max_reply_bytes = 4096;
    constexpr std::uint32_t max_pieces = 64;
    constexpr std::uint8_t packet_type_rpc_request = 8;
    constexpr std::uint8_t packet_type_rpc_response = 9;
    // Management clients identify as peer 1 on both ends of the portal connection.
    constexpr std::uint32_t portal_peer = 1;
    // CompressionAlgoPb.None
    constexpr std::uint32_t compression_none = 1;
    // ConnectorStatus
    constexpr std::uint32_t status_connected = 0;
    constexpr std::uint32_t status_disconnected = 1;
    constexpr std::uint32_t status_connecting = 2;
    // ConnectorFailure
    constexpr std::uint32_t failure_handshake_closed = 1;
    constexpr std::uint32_t failure_timeout = 2;
    constexpr std::uint32_t failure_refused = 3;
    constexpr std::uint32_t failure_other = 4;
    // The server handler gives up after this long.
    constexpr std::int32_t rpc_timeout_ms = 1000;
    // One request per connection, so a fixed transaction id cannot collide.
    constexpr std::int64_t transaction_id = 1;

    // The protobuf wire format, limited to what the messages below carry.
    struct field_t {
      std::uint64_t number;
      std::uint64_t varint;
      std::string_view bytes;
    };

    class reader_t {
    public:
      explicit reader_t(std::string_view data): data_(data) {}

      // Advances to the next field, skipping wire types these messages never use.
      bool
      next(field_t &field) {
        for (;;) {
          if (offset_ >= data_.size()) {
            return false;
          }
          const auto key = varint();
          if (failed_) {
            return false;
          }
          field = {key >> 3, 0, {}};
          if (field.number == 0) {
            failed_ = true;
            return false;
          }
          switch (key & 7) {
            case 0:
              field.varint = varint();
              return !failed_;
            case 2:
              field.bytes = bytes();
              return !failed_;
            case 1:
              skip(8);
              break;
            case 5:
              skip(4);
              break;
            default:
              failed_ = true;
              return false;
          }
          if (failed_) {
            return false;
          }
        }
      }

      bool
      failed() const {
        return failed_;
      }

    private:
      std::uint64_t
      varint() {
        std::uint64_t value = 0;
        for (unsigned shift = 0; shift < 64; shift += 7) {
          if (offset_ >= data_.size()) {
            failed_ = true;
            return 0;
          }
          const auto byte = static_cast<std::uint8_t>(data_[offset_++]);
          value |= static_cast<std::uint64_t>(byte & 0x7f) << shift;
          if (!(byte & 0x80)) {
            return value;
          }
        }
        failed_ = true;
        return 0;
      }

      std::string_view
      bytes() {
        const auto length = varint();
        if (failed_ || length > data_.size() - offset_) {
          failed_ = true;
          return {};
        }
        const auto start = offset_;
        offset_ += static_cast<std::size_t>(length);
        return data_.substr(start, static_cast<std::size_t>(length));
      }

      void
      skip(std::size_t count) {
        if (data_.size() - offset_ < count) {
          failed_ = true;
          return;
        }
        offset_ += count;
      }

      std::string_view data_;
      std::size_t offset_ = 0;
      bool failed_ = false;
    };

    class writer_t {
    public:
      void
      uint(std::uint64_t number, std::uint64_t value) {
        varint(number << 3);
        varint(value);
      }

      void
      bytes(std::uint64_t number, std::string_view value) {
        varint(number << 3 | 2);
        varint(value.size());
        out.insert(out.end(), value.begin(), value.end());
      }

      void
      message(std::uint64_t number, const writer_t &value) {
        bytes(number, {reinterpret_cast<const char *>(value.out.data()), value.out.size()});
      }

      std::vector<std::uint8_t> out;

    private:
      void
      varint(std::uint64_t value) {
        while (value >= 0x80) {
          out.push_back(static_cast<std::uint8_t>(value) | 0x80);
          value >>= 7;
        }
        out.push_back(static_cast<std::uint8_t>(value));
      }
    };

    void
    append_u32(std::vector<std::uint8_t> &out, std::uint32_t value) {
      for (unsigned shift = 0; shift < 32; shift += 8) {
        out.push_back(static_cast<std::uint8_t>(value >> shift));
      }
    }

    std::uint32_t
    read_u32(const std::uint8_t *bytes) {
      std::uint32_t value = 0;
      for (unsigned index = 0; index < 4; index++) {
        value |= static_cast<std::uint32_t>(bytes[index]) << (index * 8);
      }
      return value;
    }

    // A packet travels as [u32 little endian body length][peer manager header][payload].
    void
    append_frame(std::vector<std::uint8_t> &out, std::string_view packet, std::uint8_t packet_type) {
      append_u32(out, static_cast<std::uint32_t>(peer_manager_header_bytes + packet.size()));
      append_u32(out, portal_peer);
      append_u32(out, portal_peer);
      out.push_back(packet_type);
      out.push_back(0);
      out.push_back(1);
      out.push_back(0);
      append_u32(out, static_cast<std::uint32_t>(packet.size()));
      out.insert(out.end(), packet.begin(), packet.end());
    }

    // Only CompressionAlgoPb.None is readable here; anything else needs a codec.
    failure_e
    check_compression(std::string_view info) {
      reader_t reader(info);
      field_t field;
      while (reader.next(field)) {
        if (field.number == 1 && field.varint != compression_none) {
          return failure_e::unsupported;
        }
      }
      return reader.failed() ? failure_e::protocol : failure_e::none;
    }

    using clock_t = std::chrono::steady_clock;

#ifdef _WIN32
    // Match the server half of this exact loopback connection before sending
    // the request. Checking just the listening port would race port reuse.
    bool
    owned_by_core(const target_t &target, std::uint16_t client_port) {
      DWORD size = 0;
      const auto table_class = TCP_TABLE_OWNER_PID_CONNECTIONS;
      if (!target.process_id || !client_port ||
          GetExtendedTcpTable(nullptr, &size, FALSE, AF_INET, table_class, 0) != ERROR_INSUFFICIENT_BUFFER) {
        return false;
      }
      std::vector<std::uint8_t> buffer(size);
      if (GetExtendedTcpTable(buffer.data(), &size, FALSE, AF_INET, table_class, 0) != NO_ERROR) {
        return false;
      }
      const auto *table = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID *>(buffer.data());
      const auto loopback = htonl(INADDR_LOOPBACK);
      for (DWORD i = 0; i < table->dwNumEntries; ++i) {
        const auto &row = table->table[i];
        if (row.dwOwningPid == target.process_id && row.dwState == MIB_TCP_STATE_ESTAB &&
            row.dwLocalAddr == loopback && row.dwRemoteAddr == loopback &&
            row.dwLocalPort == htons(target.rpc_port) && row.dwRemotePort == htons(client_port)) {
          return true;
        }
      }
      return false;
    }
#endif

    // Runs one socket step within the remaining budget. Expiry closes the
    // socket, which completes any pending operation with an error.
    class step_t {
    public:
      step_t(boost::asio::io_context &io, boost::asio::ip::tcp::socket &socket, clock_t::time_point deadline):
          io_(io), socket_(socket), deadline_(deadline) {}

      template <class Start>
      bool
      run(Start start) {
        if (clock_t::now() >= deadline_) {
          expired_ = true;
          return false;
        }
        boost::asio::steady_timer timer(io_, deadline_);
        timer.async_wait([this](const boost::system::error_code &error) {
          if (!error) {
            expired_ = true;
            boost::system::error_code ignored;
            socket_.close(ignored);
          }
        });
        start([&](const boost::system::error_code &error, std::size_t) {
          error_ = error;
          timer.cancel();
        });
        io_.restart();
        io_.run();
        return !error_ && !expired_;
      }

      failure_e
      failure() const {
        return expired_ ? failure_e::timeout : failure_e::core_unreachable;
      }

      // A stable name for the socket error, for the log only.
      std::string_view
      describe_error() const {
        namespace asio = boost::asio;
        if (expired_ || error_ == asio::error::timed_out) {
          return "timeout";
        }
        if (error_ == asio::error::eof) {
          return "closed";
        }
        if (error_ == asio::error::connection_refused || error_ == boost::system::errc::connection_refused) {
          return "refused";
        }
        if (error_ == asio::error::connection_reset || error_ == boost::system::errc::connection_reset) {
          return "reset";
        }
        if (error_ == asio::error::operation_aborted || error_ == boost::system::errc::operation_canceled) {
          return "aborted";
        }
        return "socket";
      }

      int
      error_value() const {
        return error_.value();
      }

    private:
      boost::asio::io_context &io_;
      boost::asio::ip::tcp::socket &socket_;
      clock_t::time_point deadline_;
      boost::system::error_code error_;
      bool expired_ = false;
    };

    void
    note(failure_e failure, std::string_view detail, int code) {
      BOOST_LOG(warning) << "EasyTier connector RPC failed: " << describe(failure) << " (" << detail << ' ' << code << ')';
    }
  }  // namespace

  std::vector<std::uint8_t>
  list_connectors_frame(std::int64_t transaction_id, std::int32_t timeout_ms) {
    writer_t compression;
    compression.uint(1, compression_none);
    compression.uint(2, compression_none);
    writer_t descriptor;
    // The registry keys services by their proto name and service name, both
    // the service identifier here; the package is not part of the key.
    descriptor.bytes(2, "ConnectorManageRpc");
    descriptor.bytes(3, "ConnectorManageRpc");
    // Method indices are counted from one.
    descriptor.uint(4, 1);
    // An empty ListConnectorRequest selects the unambiguous default instance.
    writer_t request;
    request.uint(3, static_cast<std::uint32_t>(timeout_ms));
    writer_t packet;
    packet.uint(1, portal_peer);
    packet.uint(2, portal_peer);
    packet.uint(3, static_cast<std::uint64_t>(transaction_id));
    packet.message(4, descriptor);
    packet.message(5, request);
    packet.uint(6, 1);
    packet.uint(7, 1);
    packet.message(10, compression);
    std::vector<std::uint8_t> frame;
    append_frame(frame, {reinterpret_cast<const char *>(packet.out.data()), packet.out.size()}, packet_type_rpc_request);
    return frame;
  }

  reply_t::reply_t(std::int64_t transaction_id): transaction_id_(transaction_id) {}

  failure_e
  reply_t::feed(std::span<const std::uint8_t> rpc_packet) {
    if (rpc_packet.size() > max_frame_bytes) {
      return failure_e::protocol;
    }
    const std::string_view bytes {reinterpret_cast<const char *>(rpc_packet.data()), rpc_packet.size()};
    reader_t reader(bytes);
    field_t field;
    std::optional<std::int64_t> reply_id;
    std::optional<bool> is_request;
    std::optional<std::uint32_t> total_pieces;
    std::optional<std::uint32_t> piece_idx;
    std::string_view body;
    std::optional<std::string_view> compression;
    while (reader.next(field)) {
      switch (field.number) {
        case 3: reply_id = static_cast<std::int64_t>(field.varint); break;
        case 5: body = field.bytes; break;
        case 6: is_request = field.varint != 0; break;
        case 7: total_pieces = static_cast<std::uint32_t>(field.varint); break;
        case 8: piece_idx = static_cast<std::uint32_t>(field.varint); break;
        case 10: compression = field.bytes; break;
        default: break;
      }
    }
    // proto3 omits a false is_request, so only an explicit true is a rejection.
    if (reader.failed() || !reply_id || is_request.value_or(false) || *reply_id != transaction_id_) {
      return failure_e::protocol;
    }
    if (compression) {
      if (const auto failure = check_compression(*compression); failure != failure_e::none) {
        return failure;
      }
    }
    // A packet without piece counts is a complete single-piece reply.
    const auto count = total_pieces.value_or(1);
    const auto position = piece_idx.value_or(0);
    if (count == 0 || count > max_pieces || position >= count) {
      return failure_e::protocol;
    }
    if (total_pieces_ == 0) {
      total_pieces_ = count;
      pieces_.assign(count, {false, {}});
    }
    else if (total_pieces_ != count) {
      return failure_e::protocol;
    }
    if (pieces_[position].first) {
      return failure_e::protocol;
    }
    received_bytes_ += body.size();
    if (received_bytes_ > max_reply_bytes) {
      return failure_e::protocol;
    }
    pieces_[position] = {true, std::string(body)};
    return failure_e::none;
  }

  bool
  reply_t::complete() const {
    return total_pieces_ != 0 && std::ranges::all_of(pieces_, [](const auto &piece) { return piece.first; });
  }

  failure_e
  reply_t::finish(std::vector<connector_t> &connectors, std::optional<std::uint32_t> &rpc_error_kind) const {
    rpc_error_kind.reset();
    std::string body;
    for (const auto &[received, bytes] : pieces_) {
      if (!received) {
        return failure_e::protocol;
      }
      body += bytes;
    }
    reader_t response(body);
    field_t field;
    std::string_view payload;
    std::optional<std::string_view> error;
    while (response.next(field)) {
      switch (field.number) {
        case 1: payload = field.bytes; break;
        case 2: error = field.bytes; break;
        default: break;
      }
    }
    if (response.failed()) {
      return failure_e::protocol;
    }
    if (error) {
      // Error.error_kind is a oneof whose field number is the code.
      reader_t detail(*error);
      if (!detail.next(field) || field.number < 1 || field.number > 8) {
        return failure_e::protocol;
      }
      rpc_error_kind = static_cast<std::uint32_t>(field.number);
      return failure_e::rpc_error;
    }
    reader_t list(payload);
    while (list.next(field)) {
      if (field.number != 1) {
        continue;
      }
      connector_t connector {{}, status_connected, std::nullopt};
      reader_t entry(field.bytes);
      field_t item;
      while (entry.next(item)) {
        switch (item.number) {
          case 1: {
            reader_t url(item.bytes);
            field_t part;
            if (url.next(part) && part.number == 1 && !url.failed()) {
              connector.url = part.bytes;
            }
            break;
          }
          case 2: connector.status = static_cast<std::uint32_t>(item.varint); break;
          case 3: {
            const auto value = static_cast<std::uint32_t>(item.varint);
            if (value) {
              connector.failure = value;
            }
            break;
          }
          default: break;
        }
      }
      if (entry.failed() || connector.url.empty() || connector.status > status_connecting ||
          (connector.failure && *connector.failure > failure_other)) {
        return failure_e::protocol;
      }
      connectors.push_back(std::move(connector));
    }
    return list.failed() ? failure_e::protocol : failure_e::none;
  }

  std::optional<snapshot_t>
  parse(const std::vector<connector_t> &connectors, const std::vector<std::string> &bound_peers) {
    snapshot_t peers;
    for (const auto &peer : bound_peers) {
      peers.push_back({peer, "unknown", std::nullopt});
    }
    for (const auto &connector : connectors) {
      std::string_view address = connector.url;
      if (address.ends_with('/')) {
        address.remove_suffix(1);
      }
      const auto normalized = normalize_peer_url(address);
      if (!normalized) {
        continue;
      }
      const auto peer = std::ranges::find(peers, *normalized, &peer_state_t::peer);
      if (peer == peers.end()) {
        continue;
      }
      if (peer->state != "unknown") {
        return std::nullopt;
      }
      switch (connector.status) {
        case status_connected: peer->state = "connected"; break;
        case status_disconnected: peer->state = "disconnected"; break;
        case status_connecting: peer->state = "connecting"; break;
      }
      // The core only reports a failure while it retries; a connected or
      // unreadable state carries none.
      if (connector.failure && (connector.status == status_disconnected || connector.status == status_connecting)) {
        switch (*connector.failure) {
          case failure_handshake_closed: peer->error = "handshake_closed"; break;
          case failure_timeout: peer->error = "timeout"; break;
          case failure_refused: peer->error = "refused"; break;
          case failure_other: peer->error = "other"; break;
        }
      }
    }
    return peers;
  }

  result_t
  query(const target_t &target, std::chrono::milliseconds budget) {
    namespace asio = boost::asio;
    result_t result;
    if (target.rpc_port == 0) {
      result.failure = failure_e::core_unreachable;
      note(result.failure, "no portal", 0);
      return result;
    }
    asio::io_context io;
    asio::ip::tcp::socket socket(io);
    step_t step(io, socket, clock_t::now() + budget);
    const auto abandon = [&]() {
      result.failure = step.failure();
      note(result.failure, step.describe_error(), step.error_value());
      return result;
    };
    const asio::ip::tcp::endpoint endpoint(asio::ip::address_v4::loopback(), target.rpc_port);
    if (!step.run([&](auto done) {
          socket.async_connect(endpoint, [done](const boost::system::error_code &error) { done(error, 0); });
        })) {
      return abandon();
    }
#ifdef _WIN32
    boost::system::error_code endpoint_error;
    const auto local = socket.local_endpoint(endpoint_error);
    if (endpoint_error || !owned_by_core(target, local.port())) {
      result.failure = failure_e::owner_mismatch;
      note(result.failure, "owner verification", endpoint_error.value());
      return result;
    }
#endif
    // The buffer only borrows the frame, which must outlive the write below.
    const auto request = list_connectors_frame(transaction_id, rpc_timeout_ms);
    if (!step.run([&](auto done) { asio::async_write(socket, asio::buffer(request), done); })) {
      return abandon();
    }
    reply_t reply(transaction_id);
    std::array<std::uint8_t, peer_manager_header_bytes> header;
    while (!reply.complete()) {
      std::array<std::uint8_t, 4> length;
      if (!step.run([&](auto done) { asio::async_read(socket, asio::buffer(length), done); })) {
        return abandon();
      }
      const auto body = read_u32(length.data());
      if (body < peer_manager_header_bytes || body > max_frame_bytes) {
        result.failure = failure_e::protocol;
        note(result.failure, "frame length", static_cast<int>(body));
        return result;
      }
      std::vector<std::uint8_t> payload(body - peer_manager_header_bytes);
      if (!step.run([&](auto done) { asio::async_read(socket, asio::buffer(header), done); }) ||
          !step.run([&](auto done) { asio::async_read(socket, asio::buffer(payload), done); })) {
        return abandon();
      }
      if (header[8] != packet_type_rpc_response) {
        result.failure = failure_e::protocol;
        note(result.failure, "packet type", header[8]);
        return result;
      }
      result.failure = reply.feed(payload);
      if (result.failure != failure_e::none) {
        note(result.failure, "rpc packet", 0);
        return result;
      }
    }
    std::vector<connector_t> connectors;
    result.failure = reply.finish(connectors, result.rpc_error_kind);
    if (result.failure != failure_e::none) {
      note(result.failure, "rpc error kind", result.rpc_error_kind.value_or(0));
      return result;
    }
    auto snapshot = parse(connectors, target.bound_peers);
    if (!snapshot) {
      result.failure = failure_e::protocol;
      note(result.failure, "connector list", 0);
      return result;
    }
    result.peers = std::move(*snapshot);
    return result;
  }
}  // namespace remote_connect::connector_status
