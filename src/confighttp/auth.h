/**
 * @file src/confighttp/auth.h
 * @brief Web UI access policy and credential routes.
 */
#pragma once

#include "types.h"
#include <string>

namespace confighttp {
  bool
  authorize_browser_request(resp_https_t response, req_https_t request);
  bool
  authenticate(resp_https_t response, req_https_t request);
  bool
  authenticate_file_mapping_panel(resp_https_t response, req_https_t request);
  bool
  is_local(const req_https_t &request);
  /** True when the request comes from the Control Panel on this computer, proved by its local credential. */
  bool
  has_local_panel_credential(const req_https_t &request);
  bool
  require_localhost(resp_https_t response, req_https_t request, const std::string &action);
  bool
  require_local_panel_credential(resp_https_t response, req_https_t request, const std::string &action);
  void
  send_redirect(resp_https_t response, req_https_t request, const char *path);

  /** Clear in-memory sessions and login backoff state (tests and shutdown). */
  void
  reset_session_state();

  namespace auth {
    void
    register_routes(https_server_t &server);
  }
}  // namespace confighttp
