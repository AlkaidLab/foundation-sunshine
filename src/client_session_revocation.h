/**
 * @file src/client_session_revocation.h
 * @brief A data session's weak reference to its pairing authorization.
 */
#pragma once

#include <memory>

namespace client_session {
  struct authorization_t {};
  using authorization_ref_t = std::weak_ptr<const authorization_t>;
}  // namespace client_session
