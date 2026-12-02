#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string_view>

#include <boost/asio.hpp>
#include "crypto.h"
#include <moonlight-common-c/src/EndpointRefreshProtocol.h>

namespace stream {
  struct endpoint_refresh_stats_t {
    std::uint64_t valid_probes {};
    // Number of sequence values missing between two accepted probes. This is
    // an application-level gap count, not an end-to-end UDP loss rate.
    std::uint64_t probe_sequence_gaps {};
    std::uint64_t stale_probes {};
    std::uint64_t invalid_packets {};
    std::uint64_t challenges_generated {};
    std::uint64_t responses_validated {};
    std::uint64_t acknowledgements_generated {};
    std::uint64_t response_send_failures {};
    std::uint64_t port_changes {};
  };

  // The shared receive thread owns all validation state. The first nonzero
  // port publishes the media address, which is immutable for the rest of the stream.
  class endpoint_refresh_t {
  public:
    using endpoint_t = boost::asio::ip::udp::endpoint;
    using packet_t = std::array<unsigned char, LI_ER_PACKET_SIZE>;
    using clock = std::chrono::steady_clock;

    endpoint_refresh_t(const boost::asio::ip::address &address, uint8_t stream,
      std::string_view session, const crypto::aes_t &ri_key):
        media_address(address), stream(stream) {
      if (session.size() != id.size() || ri_key.size() != LI_ER_RI_KEY_SIZE) {
        return;
      }
      std::memcpy(id.data(), session.data(), id.size());
      valid = LiErDeriveKey(ri_key.data(), id.data(), key.data());
    }

    ~endpoint_refresh_t() { LiErWipe(key.data(), key.size()); }

    bool ready() const { return valid; }
    uint16_t port() const { return confirmed_port.load(std::memory_order_acquire); }

    bool has_unconfirmed_cross_ip_probe() const {
      return saw_cross_ip_probe.load(std::memory_order_relaxed) && !port();
    }

    std::optional<endpoint_t> confirmed_endpoint() const {
      if (const auto confirmed = port()) {
        return endpoint_t { media_address, confirmed };
      }
      return {};
    }

    endpoint_refresh_stats_t stats() const noexcept {
      return {
        valid_probes.load(std::memory_order_relaxed),
        probe_sequence_gaps.load(std::memory_order_relaxed),
        stale_probes.load(std::memory_order_relaxed),
        invalid_packets.load(std::memory_order_relaxed),
        challenges_generated.load(std::memory_order_relaxed),
        responses_validated.load(std::memory_order_relaxed),
        acknowledgements_generated.load(std::memory_order_relaxed),
        response_send_failures.load(std::memory_order_relaxed),
        port_changes.load(std::memory_order_relaxed),
      };
    }

    void record_response_send_failure() noexcept {
      response_send_failures.fetch_add(1, std::memory_order_relaxed);
    }

    std::optional<packet_t> receive(const void *data, size_t size, const endpoint_t &peer, clock::time_point now) {
      LI_ER_MESSAGE message {};
      const auto previous_port = port();
      const bool same_address = peer.address() == media_address;
      if (!valid || !peer.port() || (previous_port && !same_address) ||
          !LiErDecode(data, size, stream, id.data(), key.data(), &message)) {
        invalid_packets.fetch_add(1, std::memory_order_relaxed);
        return {};
      }

      if (message.type == LI_ER_PROBE) {
        if (message.sequence <= last_probe) {
          stale_probes.fetch_add(1, std::memory_order_relaxed);
          return {};
        }
        if (last_probe != 0 && message.sequence > last_probe && message.sequence - last_probe > 1) {
          probe_sequence_gaps.fetch_add(message.sequence - last_probe - 1, std::memory_order_relaxed);
        }
        last_probe = message.sequence;
        valid_probes.fetch_add(1, std::memory_order_relaxed);
        if (!same_address) {
          // The RTSP peer may be a proxy. Prove the UDP return path before
          // publishing any destination or acknowledging a probe from this IP.
          saw_cross_ip_probe.store(true, std::memory_order_relaxed);
          return challenge(peer, message.sequence, now);
        }
        if (peer.port() == previous_port) {
          if (now - last_ack < std::chrono::milliseconds(250)) {
            return {};
          }
          last_ack = now;
          acknowledgements_generated.fetch_add(1, std::memory_order_relaxed);
          return encode(LI_ER_ACK, message.sequence, confirmed_nonce.data());
        }
        // The RTSP IP (or the pinned UDP IP) keeps the one-way fast path.
        confirmed_port.store(peer.port(), std::memory_order_release);
        if (previous_port != 0) {
          port_changes.fetch_add(1, std::memory_order_relaxed);
        }
        last_ack = now;
        return challenge(peer, message.sequence, now);
      }
      if (message.type == LI_ER_RESPONSE && pending && peer == pending->peer &&
          now < pending->expires && message.sequence == pending->sequence &&
          std::memcmp(message.nonce, pending->nonce.data(), pending->nonce.size()) == 0) {
        if (!previous_port) {
          media_address = peer.address();
          confirmed_port.store(peer.port(), std::memory_order_release);
        }
        confirmed_nonce = pending->nonce;
        pending.reset();
        last_ack = now;
        responses_validated.fetch_add(1, std::memory_order_relaxed);
        acknowledgements_generated.fetch_add(1, std::memory_order_relaxed);
        return encode(LI_ER_ACK, message.sequence, confirmed_nonce.data());
      }
      invalid_packets.fetch_add(1, std::memory_order_relaxed);
      return {};
    }

  private:
    struct challenge_t {
      endpoint_t peer;
      uint64_t sequence;
      clock::time_point expires;
      std::array<unsigned char, LI_ER_NONCE_SIZE> nonce {};
    };

    std::optional<packet_t> challenge(const endpoint_t &peer, uint64_t sequence, clock::time_point now) {
      // A port change supersedes the old challenge even if the reply is rate limited.
      if (pending && (pending->peer != peer || now >= pending->expires)) {
        pending.reset();
      }
      if (last_challenge && now - *last_challenge < std::chrono::milliseconds(250)) {
        return {};
      }
      if (!pending) {
        challenge_t next { peer, sequence, now + std::chrono::seconds(2) };
        if (RAND_bytes(next.nonce.data(), static_cast<int>(next.nonce.size())) != 1) {
          return {};
        }
        pending = next;
      }
      // Retry the same challenge without extending its lifetime. A newer probe
      // must not invalidate a response still in flight on the original socket.
      auto reply = encode(LI_ER_CHALLENGE, pending->sequence, pending->nonce.data());
      if (reply) {
        last_challenge = now;
        challenges_generated.fetch_add(1, std::memory_order_relaxed);
        if (port()) {
          confirmed_nonce = pending->nonce;
        }
      }
      return reply;
    }

    std::optional<packet_t> encode(uint8_t type, uint64_t sequence, const unsigned char *challenge) const {
      packet_t packet {};
      if (!LiErEncode(packet.data(), type, stream, id.data(), key.data(), sequence, challenge)) {
        return {};
      }
      return packet;
    }

    boost::asio::ip::address media_address;
    uint8_t stream;
    bool valid { false };
    std::array<unsigned char, LI_ER_SESSION_SIZE> id {};
    std::array<unsigned char, LI_ER_KEY_SIZE> key {};
    std::atomic<uint16_t> confirmed_port { 0 };
    std::atomic<bool> saw_cross_ip_probe { false };
    std::atomic<std::uint64_t> valid_probes { 0 };
    std::atomic<std::uint64_t> probe_sequence_gaps { 0 };
    std::atomic<std::uint64_t> stale_probes { 0 };
    std::atomic<std::uint64_t> invalid_packets { 0 };
    std::atomic<std::uint64_t> challenges_generated { 0 };
    std::atomic<std::uint64_t> responses_validated { 0 };
    std::atomic<std::uint64_t> acknowledgements_generated { 0 };
    std::atomic<std::uint64_t> response_send_failures { 0 };
    std::atomic<std::uint64_t> port_changes { 0 };
    uint64_t last_probe { 0 };
    std::optional<challenge_t> pending;
    std::array<unsigned char, LI_ER_NONCE_SIZE> confirmed_nonce {};
    std::optional<clock::time_point> last_challenge;
    clock::time_point last_ack {};
  };

  // A cross-IP endpoint was proven by a CHALLENGE sent from the media socket
  // itself, so RTP and FEC from that socket let the OS pick the source address.
  inline boost::asio::ip::address
  media_source_address(const std::optional<boost::asio::ip::address> &refresh_rtsp_peer,
      const boost::asio::ip::address &media_peer, const boost::asio::ip::address &control_source) {
    if (refresh_rtsp_peer && *refresh_rtsp_peer != media_peer) {
      return {};
    }
    return control_source;
  }
}
