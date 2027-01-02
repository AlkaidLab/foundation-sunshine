/**
 * @file src/nvhttp/easytier_enrollment.h
 * @brief Enroll an already-paired local GameStream client for strict direct access.
 */
#pragma once

#include "src/nvhttp.h"

namespace nvhttp::easytier_enrollment {
  using resp_https_t = std::shared_ptr<web::ServerBase<SunshineHTTPS>::Response>;

  void
  challenge(resp_https_t response, req_https_t request);

  void
  complete(resp_https_t response, req_https_t request);
}  // namespace nvhttp::easytier_enrollment
