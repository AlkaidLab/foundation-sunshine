/**
 * @file src/platform/windows/dsu_server.cpp
 * @brief Local DSU motion server for Windows emulators.
 */
#include "dsu_server.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstring>
#include <random>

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
      if (!next_mac_id_) {
        // Randomize the starting address for each server instance.
        std::random_device entropy;
        const auto upper_bits = uint64_t(entropy()) << 32;
        next_mac_id_ = upper_bits | entropy();
      }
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
    controllers_ = {};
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
    packet.shared = describe_slot(slot, info_message);
    packet.header.crc32 = packet_crc({ reinterpret_cast<const uint8_t *>(&packet), sizeof(packet) });
    send_reply(peer, &packet, sizeof(packet));
  }

  void
  dsu_server_t::update_subscription(const udp::endpoint &peer, uint32_t client_id, std::span<const uint8_t> payload) {
    if (payload.size() != 2 + mac_address_t {}.size()) return;
    const auto flags = payload[0];
    const auto slot = payload[1];
    const bool by_slot = (flags & subscribe_by_slot) != 0;
    if ((flags & ~(subscribe_by_slot | subscribe_by_mac)) != 0 || (by_slot && slot >= slot_count)) return;
    const bool all_slots = flags == 0;
    std::optional<uint8_t> mac_slot;
    if ((flags & subscribe_by_mac) != 0) {
      for (uint8_t i = 0; i < slot_count; ++i) {
        if (controllers_[i] && std::ranges::equal(payload.subspan(2), controllers_[i]->mac_address)) {
          mac_slot = i;
          break;
        }
      }
    }
    if (!all_slots && !by_slot && !mac_slot) return;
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
    if (mac_slot) client.mac_slots_until[*mac_slot] = now + subscription_timeout;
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
    const auto expired = [now](auto until) { return until <= now; };
    std::erase_if(clients_, [now, expired](const auto &entry) {
      const auto &client = entry.second;
      return client.all_slots_until <= now &&
             std::ranges::all_of(client.slots_until, expired) &&
             std::ranges::all_of(client.mac_slots_until, expired);
    });
  }

  dsu_server_t::mac_address_t
  dsu_server_t::allocate_controller_mac() {
    const auto id = (*next_mac_id_)++;
    // Use the 46 available bits of a locally administered unicast address.
    const auto first = uint8_t((((id >> 40) & 0x3f) << 2) | 0x02);
    return { first, uint8_t(id >> 32), uint8_t(id >> 24), uint8_t(id >> 16), uint8_t(id >> 8), uint8_t(id) };
  }

  std::optional<uint8_t>
  dsu_server_t::find_slot(uint32_t controller_id) const {
    for (uint8_t slot = 0; slot < slot_count; ++slot) {
      if (controllers_[slot] && controllers_[slot]->id == controller_id) return slot;
    }
    return std::nullopt;
  }

  std::optional<uint8_t>
  dsu_server_t::assign_slot(uint32_t controller_id) {
    if (const auto slot = find_slot(controller_id)) return slot;
    // Prefer the original index when possible, but never evict a live pad.
    if (controller_id < slot_count && !controllers_[controller_id]) {
      controllers_[controller_id] = controller_t { controller_id, allocate_controller_mac() };
      return static_cast<uint8_t>(controller_id);
    }
    for (uint8_t slot = 0; slot < slot_count; ++slot) {
      if (!controllers_[slot]) {
        controllers_[slot] = controller_t { controller_id, allocate_controller_mac() };
        return slot;
      }
    }
    return std::nullopt;
  }

  dsu_shared_response
  dsu_server_t::describe_slot(uint8_t slot, uint32_t message_type) const {
    dsu_shared_response response {};
    response.message_type = message_type;
    response.slot = slot;
    if (controllers_[slot]) {
      response.slot_state = 2;
      response.device_model = 2;
      response.connection_type = 1;
      std::ranges::copy(controllers_[slot]->mac_address, response.mac_address);
    }
    return response;
  }

  void
  dsu_server_t::remove_controller(uint32_t controller_id) {
    std::lock_guard lock { state_mutex_ };
    const auto slot = find_slot(controller_id);
    if (!slot) return;
    controllers_[*slot].reset();
    send_controller_data(*slot, nullptr, clock_t::now());
    // A MAC subscription belongs to the old controller, not its replacement.
    for (auto &[peer, client] : clients_) {
      client.mac_slots_until[*slot] = no_lease;
    }
  }

  void
  dsu_server_t::send_motion_data(uint32_t controller_id, motion_type_e type, float x, float y, float z) {
    std::lock_guard lock { state_mutex_ };
    if (!running_) return;
    const auto slot = assign_slot(controller_id);
    if (!slot) return;

    const auto now = clock_t::now();
    auto &motion = controllers_[*slot]->motion;
    motion.motion_timestamp = std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count();
    // Cache samples even without a subscriber so INFO can discover the pad.
    if (type == motion_type_e::accelerometer) {
      motion.accelerometer_x = -x;
      motion.accelerometer_y = -z;
      motion.accelerometer_z = y;
    }
    else {
      motion.gyroscope_pitch = x;
      motion.gyroscope_yaw = -y;
      motion.gyroscope_roll = z;
    }

    send_controller_data(*slot, &motion, now);
  }

  void
  dsu_server_t::send_controller_data(uint8_t slot, const dsu_motion_data *motion, clock_t::time_point now) {
    if (clients_.empty()) return;
    dsu_data_packet packet {};
    packet.header = { server_magic, protocol_version, sizeof(packet) - sizeof(dsu_header), 0, 0 };
    packet.shared = describe_slot(slot, data_message);
    packet.left_stick_xy = 0x8080;
    packet.right_stick_xy = 0x8080;
    if (motion) {
      packet.connected = 1;
      packet.motion = *motion;
    }

    for (auto &[peer, client] : clients_) {
      if (client.all_slots_until <= now &&
          client.slots_until[slot] <= now &&
          client.mac_slots_until[slot] <= now) continue;

      packet.header.client_id = client.client_id;
      packet.packet_id = ++client.packet_counter;
      packet.header.crc32 = packet_crc({ reinterpret_cast<const uint8_t *>(&packet), sizeof(packet) });
      send_reply(peer, &packet, sizeof(packet));
    }
  }
}  // namespace platf
