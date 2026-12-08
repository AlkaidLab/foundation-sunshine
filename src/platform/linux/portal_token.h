/**
 * @file src/platform/linux/portal_token.h
 * @brief Persistence of the ScreenCast portal's restore token.
 *
 * A portal session can hand back an opaque `restore_token` from Start when it was selected with
 * `persist_mode` set. Passing it into the next SelectSources lets the portal silently restore the
 * same source instead of showing the picker again, so it must survive across Sunshine restarts.
 * The tokens are opaque: nothing is decoded here, the only rules are a sane length and no control
 * characters, and the file name is derived from a source kind we choose, never from portal data.
 */
#pragma once

#include <filesystem>
#include <string>

namespace platf::linux_portal {
  /**
   * @brief Whether `token` is acceptable to store and send back.
   * @details Empty, oversized (over 4096 bytes) and control-character tokens are rejected; the
   * portal's own tokens are URL-safe strings, but nothing here assumes a shape.
   */
  bool
  valid_restore_token(const std::string &token);

  /**
   * @brief The file a token for one source kind lives in.
   * @param appdata The directory to place the file in.
   * @param source_key A short kind name such as `monitor` or `window`.
   * @return The path, or an empty path when the key is unusable.
   * @details Keys are limited to `[a-z0-9_-]` so a caller mistake cannot escape the directory.
   */
  std::filesystem::path
  restore_token_path(const std::filesystem::path &appdata, const std::string &source_key);

  /**
   * @brief Read the stored token for a source kind.
   * @return The token, or an empty string when nothing usable is stored.
   */
  std::string
  read_restore_token(const std::string &source_key);

  /**
   * @brief Store the token for a source kind.
   * @return Whether the token was written; a failure leaves the previous file untouched.
   */
  bool
  save_restore_token(const std::string &source_key, const std::string &token);

  /**
   * @brief Forget the token for a source kind.
   */
  void
  clear_restore_token(const std::string &source_key);
}  // namespace platf::linux_portal
