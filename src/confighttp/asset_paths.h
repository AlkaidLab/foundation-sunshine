/**
 * @file src/confighttp/asset_paths.h
 * @brief Fail-closed path resolution for public image requests.
 */
#pragma once

#include <filesystem>
#include <optional>
#include <string_view>
#ifdef _WIN32
  #include <boost/algorithm/string/predicate.hpp>
  #include <boost/winapi/error_codes.hpp>
  #include <boost/winapi/file_management.hpp>
  #include <boost/winapi/get_last_error.hpp>
#endif

namespace confighttp::assets {
  // Vite writes only hashed build output into this reserved directory. Public
  // files retain stable URLs and must be checked again on every navigation.
  inline std::string_view
  asset_cache_control(const std::filesystem::path &relative) {
    auto part = relative.begin();
    if (part == relative.end() || *part++ != "assets" ||
        part == relative.end() || *part++ != "generated") return "private, no-cache";
    const auto filename = relative.filename().string();
    const auto dot = filename.rfind('.');
    if (dot == std::string::npos || dot < 9 || filename[dot - 9] != '-') return "private, no-cache";
    for (std::size_t index = dot - 8; index < dot; ++index) {
      const auto c = filename[index];
      if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-')) return "private, no-cache";
    }
    return "private, max-age=31536000, immutable";
  }

  // Compare components, never string prefixes or fs::relative (which can be
  // empty for different Windows roots). Callers must reject lexical traversal.
  inline bool
  is_child_path(const std::filesystem::path &child, const std::filesystem::path &parent) {
    if (child.empty() || parent.empty()) return false;
    auto part = child.begin();
    for (const auto &component : parent) {
      if (part == child.end() || *part != component) return false;
      ++part;
    }
    if (part == child.end()) return false;
#ifdef _WIN32
    // MinGW canonicalization does not resolve directory junctions. Inspect each
    // component before following it, including the final file (symlinks/ADS).
    auto current = parent;
    for (; part != child.end(); ++part) {
      current /= *part;
      const auto attributes = boost::winapi::GetFileAttributesW(current.c_str());
      if (attributes == boost::winapi::INVALID_FILE_ATTRIBUTES_) {
        const auto error = boost::winapi::GetLastError();
        // Let the caller report ordinary missing assets as 404. Every existing
        // ancestor has already been inspected before reaching this component.
        return error == boost::winapi::ERROR_FILE_NOT_FOUND_ || error == boost::winapi::ERROR_PATH_NOT_FOUND_;
      }
      if (attributes & boost::winapi::FILE_ATTRIBUTE_REPARSE_POINT_) return false;
    }
#endif
    return true;
  }

#ifdef _WIN32
  // Old Windows previews could include the user's wallpaper. Only remove files
  // named by the previous encoder, never follow junctions or recurse.
  inline std::error_code
  remove_legacy_previews(const std::filesystem::path &config) {
    namespace fs = std::filesystem;
    const auto directory = config / "covers" / "cache" / "poster";
    if (!is_child_path(directory, config)) return std::make_error_code(std::errc::permission_denied);
    std::error_code ec;
    fs::directory_iterator it(directory, ec), end;
    if (ec == std::errc::no_such_file_or_directory) return {};
    std::error_code failure;
    for (; !ec && it != end; it.increment(ec)) {
      const auto name = it->path().filename().native();
      const auto split = name.find_first_not_of(L"0123456789");
      if (split == 0 || split > 20) continue;
      const auto suffix = std::wstring_view(name).substr(split);
      if (suffix != L"-preview.png" && suffix != L"-preview.jpg" && suffix != L"-full.png") continue;
      std::error_code file_error;
      if (is_child_path(it->path(), config) && it->is_regular_file(file_error)) fs::remove(it->path(), file_error);
      if (file_error) failure = file_error;
    }
    return ec ? ec : failure;
  }
#endif

  inline std::optional<std::filesystem::path>
  resolve_boxart_path(const std::filesystem::path &assets, const std::filesystem::path &covers, const std::filesystem::path &requested) {
    namespace fs = std::filesystem;
    // Reject roots before canonicalization: a UNC request must never initiate
    // a network filesystem lookup. Colons also exclude Windows drive-relative
    // paths and alternate data streams. NULs must not reach filesystem APIs.
    const auto &name = requested.native();
    if (requested.empty() || requested.has_root_path() ||
        name.find(fs::path::value_type(':')) != fs::path::string_type::npos ||
        name.find(fs::path::value_type('\0')) != fs::path::string_type::npos) return std::nullopt;
    for (const auto &part : requested) {
      if (part == "..") return std::nullopt;
    }

    for (const auto &root : { assets, covers }) {
      std::error_code ec;
      const auto canonical_root = fs::weakly_canonical(root, ec);
      if (ec || canonical_root.empty()) continue;
      if (!is_child_path(canonical_root / requested, canonical_root)) continue;
      const auto candidate = fs::weakly_canonical(canonical_root / requested, ec);
      if (ec || !is_child_path(candidate, canonical_root)) continue;
      if (root == assets && candidate.parent_path() != canonical_root) continue;
#ifdef _WIN32
      // Block the old cache even before migration or when files are locked.
      if (root == covers) {
        const auto relative = candidate.lexically_relative(canonical_root).lexically_normal();
        const auto matches = [](std::wstring_view component, std::wstring_view expected) {
          return boost::iequals(component.substr(0, component.find_last_not_of(L" .") + 1), expected);
        };
        auto part = relative.begin();
        if (part != relative.end() && matches(part->native(), L"cache") &&
            ++part != relative.end() && matches(part->native(), L"poster")) continue;
      }
#endif
      if (fs::is_regular_file(candidate, ec) && !ec) return candidate;
    }
    return std::nullopt;
  }
}  // namespace confighttp::assets
