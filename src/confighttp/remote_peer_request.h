#pragma once

#include <optional>
#include <string_view>

#include <nlohmann/json.hpp>

#include "src/remote_connect/peer_url.h"
#include "src/remote_connect/service.h"
#include "src/remote_connect/settings.h"

namespace confighttp::configuration {
  struct remote_peer_request_t {
    remote_connect::peer_configuration_t peers;
    remote_connect::peer_configuration_t expected;
    bool confirm_stop = false;
  };

  inline std::optional<remote_peer_request_t>
  parse_remote_peer_request(std::string_view body) {
    using json = nlohmann::json;
    if (body.size() > 256 * 1024) return std::nullopt;
    auto input = json::parse(body, nullptr, false);
    if (!input.contains("expected")) return std::nullopt;

    const auto read_peers = [](const json &values, std::vector<std::string> &peers, std::size_t limit) {
      if (!values.is_array() || values.size() > limit) return false;
      for (const auto &peer : values) {
        if (!peer.is_string()) return false;
        peers.push_back(peer.get<std::string>());
      }
      return true;
    };
    const auto read_catalogue = [&](const json &value, remote_connect::peer_configuration_t &catalogue) {
      if (!value.contains("peers") || !value.contains("boundPeers") ||
          !read_peers(value["peers"], catalogue.saved_peers, remote_connect::max_saved_peers) ||
          !read_peers(value["boundPeers"], catalogue.bound_peers, 3)) return false;
      if (!value.contains("peerNames")) return value.size() == 2;
      const auto &names = value["peerNames"];
      if (value.size() != 3 || !names.is_object() || names.size() > remote_connect::max_saved_peers) return false;
      for (const auto &[peer, name] : names.items()) {
        if (!name.is_string()) return false;
        catalogue.peer_names.emplace(peer, name.get<std::string>());
      }
      return true;
    };

    remote_peer_request_t update;
    const auto &base = input["expected"];
    if (!base.contains("peerNames") || !read_catalogue(base, update.expected)) return std::nullopt;
    input.erase("expected");
    if (input.contains("confirmStop")) {
      if (!input["confirmStop"].is_boolean()) return std::nullopt;
      update.confirm_stop = input["confirmStop"].get<bool>();
      input.erase("confirmStop");
    }

    auto &peers = update.peers;
    if (input.size() == 1 && input.contains("peer") && input["peer"].is_string()) {
      peers.saved_peers.push_back(input["peer"].get<std::string>());
      peers.bound_peers = peers.saved_peers;
    }
    else if (input.size() == 1 && input.contains("peers")) {
      if (!read_peers(input["peers"], peers.saved_peers, 3)) return std::nullopt;
      peers.bound_peers = peers.saved_peers;
    }
    else if (!read_catalogue(input, peers)) {
      return std::nullopt;
    }
    // Shorthand writes retain names from the same snapshot checked at commit.
    if (!input.contains("peerNames")) {
      for (const auto &peer : peers.saved_peers) {
        const auto normalized = remote_connect::normalize_peer_url(peer);
        if (!normalized) return std::nullopt;
        const auto name = update.expected.peer_names.find(*normalized);
        if (name != update.expected.peer_names.end()) peers.peer_names.emplace(*name);
      }
    }
    return update;
  }
}  // namespace confighttp::configuration
