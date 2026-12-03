#pragma once

#include <filesystem>
#include <string_view>

namespace remote_connect::protected_file {
  // Replaces the contents of a file whose integrity matters as much as a
  // secret's, in one step: the new contents go to a temporary file beside the
  // old one, access to that file is restricted on Windows to SYSTEM,
  // administrators and its owner, and it is then moved over the previous
  // file. A failure leaves the previous file as it was.
  //
  // Not for a file that another account has to read: the EasyTier core that
  // Sunshine starts runs as the signed-in user, who is none of those three.
  bool
  store(const std::filesystem::path &path, std::string_view contents);
}  // namespace remote_connect::protected_file
