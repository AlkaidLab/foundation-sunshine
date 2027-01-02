#pragma once
#include "file_transfer_http.h"
#include <nlohmann/json_fwd.hpp>
namespace file_drop {
  void
  device(std::shared_ptr<web::detail::ResponseBuffer> response, const web::Request &request);
  void
  panel(file_transfer_http::resp_https_t response, const web::Request &request);
  void
  stopped(uint64_t sid);
  void
  expire();
  bool
  valid_manifest(const nlohmann::json &manifest, uint64_t file_limit, uint64_t batch_limit);
}  // namespace file_drop
