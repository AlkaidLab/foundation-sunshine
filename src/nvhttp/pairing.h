#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <variant>

#include <openssl/x509.h>

#include "src/client_session_revocation.h"
#include "src/nvhttp.h"

namespace nvhttp::pairing {

  using resp_https_t = std::shared_ptr<typename web::ServerBase<SunshineHTTPS>::Response>;
  using req_https_t = std::shared_ptr<typename web::ServerBase<SunshineHTTPS>::Request>;
  using resp_http_t = std::shared_ptr<typename web::ServerBase<web::HTTP>::Response>;
  using req_http_t = std::shared_ptr<typename web::ServerBase<web::HTTP>::Request>;

  void
  set_credentials(const std::string &pkey, const std::string &cert);

  void
  load_state();

  std::string
  client_uuid_for_cert(const X509 *cert);

  client_session::authorization_ref_t
  session_authorization(std::variant<std::string_view, const X509 *> peer);

  const char *
  verify_client_certificate(X509 *cert, bool close_verify_safe);

  web::PeerVerification
  verify_https_peer(SSL *ssl, bool close_verify_safe);

  void
  reject_https_peer(resp_https_t response, req_https_t request, web::PeerVerification verification);

  void
  pair_https(resp_https_t response, req_https_t request);

  void
  pair_http(resp_http_t response, req_http_t request);

}  // namespace nvhttp::pairing
