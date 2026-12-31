/**
 * @file src/confighttp/network.h
 * @brief Route registration for network reachability.
 */
#pragma once

#include "src/confighttp/types.h"
#include "src/network_reachability.h"

#include <optional>

namespace confighttp::network {
  /** The reachability probe for this host's configured ports, certificate and addresses. */
  reachability::probe_options_t
  configured_probe(bool ask_outside = false);

  struct probe_request_t {
    reachability::probe_options_t options;
    bool refresh;
  };

  /// Resolve the requested target without running any probes.
  std::optional<probe_request_t>
  probe_for_request(const web::Request &request);

  void
  register_routes(confighttp::https_server_t &server);
}  // namespace confighttp::network
