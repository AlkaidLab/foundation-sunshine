#pragma once

#include <string>
#include <vector>

namespace remote_connect {

  struct enrollment_t {
    std::string virtual_ip;
    std::string network_name;
    std::string network_secret;
    std::vector<std::string> discovery_peers;
    bool latency_first = true;
  };

}  // namespace remote_connect
