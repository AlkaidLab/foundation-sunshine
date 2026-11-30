/**
 * @file src/platform/linux/portal_paths.h
 * @brief Path rules of the xdg-desktop-portal Request/Session objects.
 *
 * A client that wants to talk to the portal has to know two paths before it calls anything:
 * the Request path is derived from the caller's unique bus name and the `handle_token` it
 * sends, and the Session path from the same name and `session_handle_token`. Registering the
 * Request path up front (so the unicast Response cannot be missed) only works when the
 * derivation is right, so it lives here as pure, dependency-free code with unit tests instead
 * of being re-derived at every call site.
 *
 * The rules come from the portal documentation and match what xdg-desktop-portal 1.22 does
 * on this box (`:1.540` + `sunshine_portal_probe` → `/org/freedesktop/portal/desktop/request/1_540/sunshine_portal_probe`).
 */
#pragma once

#include <string>
#include <string_view>

namespace platf::linux_portal {

  /**
   * @brief Escape a bus unique name for use in an object path.
   *
   * `:1.538` becomes `1_538`; the leading colon is dropped and every dot becomes an underscore.
   * @return The escaped name, or an empty string when `unique_name` is not a unique name.
   */
  inline std::string
  escaped_sender(std::string_view unique_name) {
    if (unique_name.empty() || unique_name.front() != ':') {
      return {};
    }

    std::string escaped;
    escaped.reserve(unique_name.size());
    for (const char character : unique_name) {
      if (character == ':') {
        continue;
      }
      escaped.push_back(character == '.' ? '_' : character);
    }

    return escaped.empty() ? std::string {} : escaped;
  }

  /**
   * @brief Whether a token is acceptable to the portal.
   *
   * Tokens are used verbatim in object paths, so only letters, digits and underscores are
   * accepted, and the token may not be empty.
   */
  inline bool
  valid_call_token(std::string_view token) {
    if (token.empty()) {
      return false;
    }

    for (const char character : token) {
      const bool allowed = (character >= 'a' && character <= 'z') ||
                           (character >= 'A' && character <= 'Z') ||
                           (character >= '0' && character <= '9') ||
                           character == '_';
      if (!allowed) {
        return false;
      }
    }

    return true;
  }

  /**
   * @brief Path of the Request object that answers a portal method call.
   * @return The path, or an empty string when the sender name or the token is unusable.
   */
  inline std::string
  request_path(std::string_view unique_name, std::string_view handle_token) {
    const auto sender = escaped_sender(unique_name);
    if (sender.empty() || !valid_call_token(handle_token)) {
      return {};
    }

    return "/org/freedesktop/portal/desktop/request/" + sender + "/" + std::string { handle_token };
  }

  /**
   * @brief Path of the Session object created by `CreateSession`.
   * @return The path, or an empty string when the sender name or the token is unusable.
   */
  inline std::string
  session_path(std::string_view unique_name, std::string_view session_handle_token) {
    const auto sender = escaped_sender(unique_name);
    if (sender.empty() || !valid_call_token(session_handle_token)) {
      return {};
    }

    return "/org/freedesktop/portal/desktop/session/" + sender + "/" + std::string { session_handle_token };
  }

}  // namespace platf::linux_portal
