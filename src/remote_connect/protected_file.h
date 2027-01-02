#pragma once

#include <filesystem>
#include <string_view>

namespace remote_connect::protected_file {
  // Create a real state directory. Refuse links before reading or writing its files.
  bool ensure_directory(const std::filesystem::path &path);

  // Replaces the contents of a file whose integrity matters as much as a
  // secret's, in one step: the new contents go to a temporary file beside the
  // old one, access to that file is restricted on Windows to SYSTEM,
  // administrators and its owner, and it is then moved over the previous
  // file. If durability cannot be confirmed, this returns false even when
  // the replacement is already visible.
  bool
  store(const std::filesystem::path &path, std::string_view contents);

#ifdef _WIN32
  // Atomically publishes the file with an ACL for SYSTEM and Administrators.
  // Returns an open Windows handle that keeps the published file protected
  // against writes and replacement, or nullptr if publication failed.
  void *
  store_locked(const std::filesystem::path &path, std::string_view contents);
#endif
}  // namespace remote_connect::protected_file
