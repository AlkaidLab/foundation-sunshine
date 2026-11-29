/**
 * @file src/client_session_revocation.h
 * @brief Revocation state shared by one pairing generation and its data sessions.
 */
#pragma once

#include <atomic>
#include <memory>

namespace client_session {
  using revocation_flag_t = std::shared_ptr<const std::atomic_bool>;
}  // namespace client_session
