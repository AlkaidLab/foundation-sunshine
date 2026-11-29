/**
 * @file src/platform/windows/dsu_server.cpp
 * @brief Local DSU motion server for Windows emulators.
 */
#include "dsu_server.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstring>
#include <limits>

#include <boost/crc.hpp>

#include "src/logging_severity.h"

#ifdef _WIN32
  #include <mstcpip.h>
#endif

namespace platf {
  namespace {
    using namespace std::chrono_literals;

    // https://v1993.github.io/cemuhook-protocol/
    constexpr uint32_t client_magic = 0x43555344;  // DSUC
    constexpr uint32_t server_magic = 0x53555344;  // DSUS
    constexpr uint16_t protocol_version = 1001;
    constexpr uint32_t info_message = 0x100001;
    constexpr uint32_t data_message = 0x100002;
    constexpr size_t message_header_size = sizeof(dsu_header) + sizeof(uint32_t);
    constexpr size_t crc_offset = offsetof(dsu_header, crc32);
    constexpr size_t max_datagram_size = 100;
    constexpr uint8_t subscribe_by_slot = 1;
    constexpr uint8_t subscribe_by_mac = 2;
    // Keep the virtual controller identity previously advertised in INFO.
    constexpr std::array<uint8_t, 6> virtual_mac { 1, 0, 0, 0, 0, 0 };

    static_assert(std::endian::native == std::endian::little);
    static_assert(sizeof(dsu_header) == 16);
    static_assert(sizeof(dsu_info_response) == 32);
    static_assert(sizeof(dsu_data_packet) == 100);

    uint32_t
    read_uint32(const uint8_t *data) {
      uint32_t value;
      std::memcpy(&value, data, sizeof(value));
      return value;
    }

    uint32_t
    packet_crc(std::span<const uint8_t> packet) {
      constexpr std::array<uint8_t, sizeof(uint32_t)> zero_crc {};
      boost::crc_32_type crc;
      crc.process_bytes(packet.data(), crc_offset);
      crc.process_bytes(zero_crc.data(), zero_crc.size());
      auto suffix = packet.subspan(crc_offset + zero_crc.size());
      crc.process_bytes(suffix.data(), suffix.size());
      return crc.checksum();
    }

    bool
    ignored_socket_error(const boost::system::error_code &ec) {
      return ec == boost::asio::error::would_block || ec == boost::asio::error::try_again ||
             ec == boost::asio::error::connection_reset || ec == boost::asio::error::message_size;
    }
  }  // namespace

  dsu_server_t::dsu_server_t(uint16_t port):
      port_(port) {}

  dsu_server_t::~dsu_server_t() {
    stop();
  }

  int
  dsu_server_t::start() {
    std::lock_guard lifecycle_lock { lifecycle_mutex_ };
    std::lock_guard state_lock { state_mutex_ };
    if (running_) return 0;

    udp::endpoint endpoint;
    try {
      socket_.open(udp::v4());
#ifdef _WIN32
      const BOOL exclusive = TRUE;
      if (::setsockopt(socket_.native_handle(), SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
            reinterpret_cast<const char *>(&exclusive), sizeof(exclusive)) == SOCKET_ERROR) {
        throw boost::system::system_error(WSAGetLastError(), boost::asio::error::get_system_category());
      }

      BOOL report_udp_reset = FALSE;
      DWORD bytes_returned = 0;
      ::WSAIoctl(socket_.native_handle(), SIO_UDP_CONNRESET,
        &report_udp_reset, sizeof(report_udp_reset), nullptr, 0, &bytes_returned, nullptr, nullptr);
#endif
      // DSU has no peer authentication. The documented peer is an emulator
      // running on the Sunshine host.
      socket_.bind({ boost::asio::ip::address_v4::loopback(), port_ });
      socket_.non_blocking(true);
      endpoint = socket_.local_endpoint();
      running_ = true;
      server_thread_ = std::thread(&dsu_server_t::server_loop, this);
    }
    catch (const std::exception &error) {
      running_ = false;
      boost::system::error_code ignored;
      socket_.close(ignored);
      BOOST_LOG(warning) << "Could not start the DSU server on 127.0.0.1:" << port_ << ": " << error.what();
      return -1;
    }
    BOOST_LOG(info) << "DSU server listening on " << endpoint;
    return 0;
  }

  void
  dsu_server_t::stop() {
    std::lock_guard lifecycle_lock { lifecycle_mutex_ };
    {
      std::lock_guard state_lock { state_mutex_ };
      running_ = false;
    }
    if (server_thread_.joinable()) server_thread_.join();

    std::lock_guard state_lock { state_mutex_ };
    boost::system::error_code ignored;
    socket_.close(ignored);
    clients_.clear();
    motion_data_.clear();
    packet_counter_ = 0;
  }

  std::optional<boost::asio::ip::udp::endpoint>
  dsu_server_t::local_endpoint() const {
    std::lock_guard lock { state_mutex_ };
    if (!running_) return std::nullopt;
    boost::system::error_code ec;
    const auto endpoint = socket_.local_endpoint(ec);
    if (ec) return std::nullopt;
    return endpoint;
  }

  size_t
  dsu_server_t::get_client_count() const {
    std::lock_guard lock { state_mutex_ };
    return clients_.size();
  }

  void
  dsu_server_t::server_loop() {
    // The extra byte also detects truncation on platforms that return the
    // receive buffer length without reporting message_size.
    std::array<uint8_t, max_datagram_size + 1> buffer;
    auto next_cleanup = clock_t::now();
    for (;;) {
      {
        std::lock_guard lock { state_mutex_ };
        if (!running_) return;

        udp::endpoint peer;
        boost::system::error_code ec;
        const auto received = socket_.receive_from(boost::asio::buffer(buffer), peer, 0, ec);
        if (!ec && received <= max_datagram_size) {
          try {
            handle_request(peer, std::span(buffer).first(received));
          }
          catch (const std::exception &error) {
            BOOST_LOG(warning) << "Failed to handle a DSU request: " << error.what();
          }
        }
        else if (ec && !ignored_socket_error(ec)) {
          BOOST_LOG(debug) << "DSU receive failed: " << ec.message();
        }

        const auto now = clock_t::now();
        if (now >= next_cleanup) {
          expire_subscriptions(now);
          next_cleanup = now + 500ms;
        }
      }
      std::this_thread::sleep_for(5ms);
    }
  }

  void
  dsu_server_t::handle_request(const udp::endpoint &peer, std::span<const uint8_t> datagram) {
    if (!peer.address().is_loopback() || datagram.size() < message_header_size) {
      return;
    }
    dsu_header header;
    std::memcpy(&header, datagram.data(), sizeof(header));
    if (header.magic != client_magic || header.version != protocol_version) return;

    const auto length = sizeof(header) + header.length;
    if (length < message_header_size || length > datagram.size()) return;
    // The header defines the CRC-covered extent, including when a client pads a datagram.
    const auto packet = datagram.first(length);
    if (packet_crc(packet) != header.crc32) return;

    const auto type = read_uint32(packet.data() + sizeof(header));
    const auto payload = packet.subspan(message_header_size);
    if (type == info_message && payload.size() >= sizeof(uint32_t)) {
      const auto count = read_uint32(payload.data());
      const auto slot_bytes = payload.subspan(sizeof(uint32_t));
      // Cemu sends a four-entry array even when only one slot is requested.
      if (count > slot_bytes.size() || slot_bytes.size() > slot_count) return;
      const auto slots = slot_bytes.first(count);
      if (std::ranges::any_of(slots, [](uint8_t slot) { return slot >= slot_count; })) {
        return;
      }
      for (auto slot : slots) send_info(peer, header.client_id, slot);
    }
    else if (type == data_message) {
      update_subscription(peer, header.client_id, payload);
    }
  }

  void
  dsu_server_t::send_info(const udp::endpoint &peer, uint32_t client_id, uint8_t slot) {
    dsu_info_response packet {};
    packet.header = { server_magic, protocol_version, sizeof(packet) - sizeof(dsu_header), 0, client_id };
    packet.shared.message_type = info_message;
    packet.shared.slot = slot;
    packet.shared.slot_state = 2;
    packet.shared.device_model = 2;
    packet.shared.connection_type = 2;
    packet.shared.battery_status = 2;
    std::ranges::copy(virtual_mac, packet.shared.mac_address);

    packet.header.crc32 = packet_crc({ reinterpret_cast<const uint8_t *>(&packet), sizeof(packet) });
    send_reply(peer, &packet, sizeof(packet));
  }

  void
  dsu_server_t::update_subscription(const udp::endpoint &peer, uint32_t client_id, std::span<const uint8_t> payload) {
    if (payload.size() != 2 + virtual_mac.size()) return;
    const auto flags = payload[0];
    const auto slot = payload[1];
    const bool by_slot = (flags & subscribe_by_slot) != 0;
    if ((flags & ~(subscribe_by_slot | subscribe_by_mac)) != 0 || (by_slot && slot >= slot_count)) return;
    const bool all_slots = flags == 0 ||
                           ((flags & subscribe_by_mac) != 0 && std::ranges::equal(payload.subspan(2), virtual_mac));
    if (!all_slots && !by_slot) return;

    const auto now = clock_t::now();
    expire_subscriptions(now);
    auto found = clients_.find(peer);
    if (found == clients_.end()) {
      if (clients_.size() >= max_clients) return;
      found = clients_.try_emplace(peer).first;
    }
    auto &client = found->second;
    // A new client using a previously subscribed socket must register its own slots.
    if (client.client_id != client_id) {
      client = {};
      client.client_id = client_id;
    }
    if (all_slots) client.all_slots_until = now + subscription_timeout;
    if (by_slot) client.slots_until[slot] = now + subscription_timeout;
  }

  void
  dsu_server_t::send_reply(const udp::endpoint &peer, const void *packet, size_t size) {
    boost::system::error_code ec;
    socket_.send_to(boost::asio::buffer(packet, size), peer, 0, ec);
    if (ec && !ignored_socket_error(ec)) {
      BOOST_LOG(debug) << "DSU send failed: " << ec.message();
    }
  }

  void
  dsu_server_t::expire_subscriptions(clock_t::time_point now) {
    std::erase_if(clients_, [now](const auto &entry) {
      const auto &client = entry.second;
      return client.all_slots_until <= now &&
             std::ranges::none_of(client.slots_until, [now](auto until) { return until > now; });
    });
  }

  void
  dsu_server_t::send_motion_data(uint32_t controller_id, motion_type_e type, float x, float y, float z) {
    std::lock_guard lock { state_mutex_ };
    if (!running_ || clients_.empty() || controller_id > std::numeric_limits<uint8_t>::max()) return;

    const auto now = clock_t::now();
    auto &motion = motion_data_[controller_id];
    motion.motion_timestamp = std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count();
    // Preserve the DSU axes used by the emulators while accepting zero samples.
    if (type == motion_type_e::accelerometer) {
      motion.accelerometer_x = -x;
      motion.accelerometer_y = -z;
      motion.accelerometer_z = y;
    }
    else {
      motion.gyroscope_pitch = x;
      motion.gyroscope_yaw = -z;
      motion.gyroscope_roll = y;
    }

    dsu_data_packet packet {};
    packet.header = { server_magic, protocol_version, sizeof(packet) - sizeof(dsu_header), 0, 0 };
    packet.shared.message_type = data_message;
    packet.shared.slot = static_cast<uint8_t>(controller_id);
    packet.shared.slot_state = 2;
    packet.shared.device_model = 2;
    packet.shared.connection_type = 1;
    std::ranges::copy(virtual_mac, packet.shared.mac_address);
    packet.connected = 1;
    packet.motion = motion;

    for (const auto &[peer, client] : clients_) {
      if (client.all_slots_until <= now &&
          (controller_id >= slot_count || client.slots_until[controller_id] <= now)) continue;

      packet.header.client_id = client.client_id;
      packet.packet_id = ++packet_counter_;
      packet.header.crc32 = packet_crc({ reinterpret_cast<const uint8_t *>(&packet), sizeof(packet) });
      send_reply(peer, &packet, sizeof(packet));
    }
  }
}  // namespace platf
