#pragma once

#include <string>

namespace remote_connect {



  struct enrollment_t {
    std::string profile;
    std::string virtual_ip;
    std::string network_name;
    std::string network_secret;
    std::string peer;
  };

}  // namespace remote_connect
