#pragma once

#include "service.h"

#include <nlohmann/json.hpp>

namespace remote_connect {
  // Pairing invitations carry the same connection fields as a v1 grant.
  inline nlohmann::json
  enrollment_json(const lan_enrollment_result_t &config) {
    return {
      { "version", 1 },
      { "network_name", config.network_name },
      { "host_public_key", config.host_public_key },
      { "client_public_key", config.client_public_key },
      { "client_private_key", config.client_private_key },
      { "host_virtual_ipv4", config.host_virtual_ipv4 },
      { "client_virtual_ipv4", config.client_virtual_ipv4 },
      { "discovery_peers", config.discovery_peers },
      { "http_port", config.http_port },
    };
  }
}  // namespace remote_connect
