#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>

#include "src/endpoint_refresh.h"
#include "src/thread_safe.h"

extern "C" {
#include <moonlight-common-c/src/Video.h>
}

namespace stream {
  using av_session_id_t = std::variant<boost::asio::ip::address, std::string>;
  using message_queue_t = std::shared_ptr<safe::queue_t<endpoint_refresh_t::endpoint_t>>;
  using endpoint_refresh_ptr = std::shared_ptr<endpoint_refresh_t>;

  inline boost::asio::ip::address
  media_source_address(const std::optional<boost::asio::ip::address> &refresh_rtsp_peer,
      const boost::asio::ip::address &media_peer, const boost::asio::ip::address &control_source) {
    if (refresh_rtsp_peer && *refresh_rtsp_peer != media_peer) {
      // The cross-IP challenge used send_to() on this media socket. Let the
      // same socket and route select the source for RTP and FEC as well.
      return {};
    }
    return control_source;
  }

  // One router per media socket, owned by the receive thread. Only a validated
  // initial endpoint is ever delivered to the waiting capture thread.
  class media_ping_router_t {
  public:
    void update(const av_session_id_t &id, message_queue_t initial, endpoint_refresh_ptr refresh) {
      if (initial) {
        routes.try_emplace(id, route_t { std::move(initial), std::move(refresh) });
      }
      else if (refresh) {
        // The capture thread has consumed its endpoint. Keep handling refreshes.
        routes.insert_or_assign(id, route_t { nullptr, std::move(refresh) });
      }
      else {
        routes.erase(id);
      }
    }

    template<class SendReply>
    void receive(std::string_view packet, const endpoint_refresh_t::endpoint_t &peer,
        endpoint_refresh_t::clock::time_point now, SendReply &&send_reply) {
      if (packet.starts_with("EAPR")) {
        if (packet.size() != LI_ER_PACKET_SIZE) return;
        const auto route = routes.find(std::string { packet.substr(8, LI_ER_SESSION_SIZE) });
        if (route == routes.end() || !route->second.refresh) return;

        const auto &refresh = route->second.refresh;
        const bool waiting = route->second.initial && !refresh->port();
        const auto reply = refresh->receive(packet.data(), packet.size(), peer, now);
        if (waiting) {
          if (const auto confirmed = refresh->confirmed_endpoint()) {
            route->second.initial->raise(*confirmed);
          }
        }
        if (reply) send_reply(*reply, peer, refresh);
        return;
      }

      av_session_id_t id;
      if (packet == "PING") {
        id = peer.address(); // Only legacy sessions register an address key.
      }
      else if (packet.size() >= sizeof(SS_PING)) {
        id = std::string { packet.substr(0, sizeof(SS_PING::payload)) };
      }
      else {
        return;
      }
      const auto route = routes.find(id);
      if (route != routes.end() && !route->second.refresh && route->second.initial) {
        route->second.initial->raise(peer);
      }
    }

  private:
    struct route_t {
      message_queue_t initial;
      endpoint_refresh_ptr refresh;
    };
    std::unordered_map<av_session_id_t, route_t> routes;
  };
} // namespace stream
