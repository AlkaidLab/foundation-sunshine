#pragma once

#include <string>
#include <vector>

namespace remote_connect {

  // Observed on the host. Provider names come from the running tunnel,
  // never from a client name, query parameter or forwarding header.
  enum class source_kind_e { unknown, lan, overlay };

  struct connection_source_t {
    source_kind_e kind = source_kind_e::unknown;
    std::string provider;
    std::string address;
    std::string invite_id;

    bool operator==(const connection_source_t &) const = default;
  };

  struct enrollment_t {
    std::string virtual_ip;
    std::string network_name;
    std::string network_secret;
    std::vector<std::string> discovery_peers;
    bool latency_first = true;
  };

}  // namespace remote_connect
