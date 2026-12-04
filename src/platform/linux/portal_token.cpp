/**
 * @file src/platform/linux/portal_token.cpp
 * @brief Storage for the ScreenCast portal's restore token.
 */
#include "src/platform/linux/portal_token.h"

#include <cstddef>
#include <fstream>
#include <iterator>
#include <system_error>

#include <sys/stat.h>

#include <boost/log/trivial.hpp>

#include "src/platform/common.h"

using namespace std::literals;

namespace platf::linux_portal {
  namespace {
    namespace fs = std::filesystem;

    // Upper bound from nothing in the spec: a token is a short opaque handle, and a runaway file
    // is better treated as corrupt than copied into a D-Bus message.
    constexpr std::size_t k_max_token_size = 4096;

    constexpr auto k_file_prefix = "portal_restore_token"sv;

    bool
    valid_key(const std::string &source_key) {
      if (source_key.empty()) {
        return false;
      }

      for (const auto ch: source_key) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
        if (!ok) {
          return false;
        }
      }

      return true;
    }

  }  // namespace

  bool
  valid_restore_token(const std::string &token) {
    if (token.empty() || token.size() > k_max_token_size) {
      return false;
    }

    for (const auto ch: token) {
      if (static_cast<unsigned char>(ch) < 0x20 || ch == 0x7f) {
        return false;
      }
    }

    return true;
  }

  fs::path
  restore_token_path(const fs::path &appdata, const std::string &source_key) {
    if (!valid_key(source_key)) {
      return {};
    }

    return appdata / (std::string { k_file_prefix } + "_" + source_key);
  }

  std::string
  read_restore_token(const std::string &source_key) {
    const auto path = restore_token_path(platf::appdata(), source_key);
    if (path.empty()) {
      return {};
    }

    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) {
      return {};
    }

    std::ifstream stream { path, std::ios::binary };
    if (!stream) {
      return {};
    }

    std::string token;
    std::copy(std::istreambuf_iterator<char> { stream }, std::istreambuf_iterator<char> {}, std::back_inserter(token));

    if (!valid_restore_token(token)) {
      BOOST_LOG(warning) << "Ignoring the stored portal restore token for "sv << source_key << ": it is not a token"sv;
      return {};
    }

    return token;
  }

  bool
  save_restore_token(const std::string &source_key, const std::string &token) {
    if (!valid_restore_token(token)) {
      return false;
    }

    const auto path = restore_token_path(platf::appdata(), source_key);
    if (path.empty()) {
      return false;
    }

    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);

    const auto temp_path = path.string() + ".tmp";
    {
      std::ofstream stream { temp_path, std::ios::binary | std::ios::trunc };
      if (!stream) {
        BOOST_LOG(warning) << "Could not open "sv << temp_path << " for the portal restore token"sv;
        return false;
      }

      stream << token;
      if (!stream) {
        BOOST_LOG(warning) << "Could not write the portal restore token to "sv << temp_path;
        fs::remove(temp_path, ec);
        return false;
      }
    }

    // The portal tokens are not secrets, but a file readable by other users buys nothing.
    ::chmod(temp_path.c_str(), S_IRUSR | S_IWUSR);

    fs::rename(temp_path, path, ec);
    if (ec) {
      BOOST_LOG(warning) << "Could not move the portal restore token into place: "sv << ec.message();
      fs::remove(temp_path, ec);
      return false;
    }

    return true;
  }

  void
  clear_restore_token(const std::string &source_key) {
    const auto path = restore_token_path(platf::appdata(), source_key);
    if (path.empty()) {
      return;
    }

    std::error_code ec;
    fs::remove(path, ec);
  }
}  // namespace platf::linux_portal
