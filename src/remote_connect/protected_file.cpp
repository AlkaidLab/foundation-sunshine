#include "protected_file.h"

#include <fstream>
#include <limits>
#include <string>
#include <system_error>

#ifdef _WIN32
  #include <windows.h>
  #include <sddl.h>
  #include <openssl/rand.h>
#endif

namespace remote_connect::protected_file {
  namespace {
#ifndef _WIN32
    bool
    write_all(const std::filesystem::path &path, std::string_view contents) {
      std::ofstream out(path, std::ios::binary | std::ios::trunc);
      if (!out.is_open()) return false;
      out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
      out.flush();
      const bool written = out.good();
      out.close();
      return written && !out.fail();
    }
#endif

#ifdef _WIN32
    // Create the temporary file with the restrictive ACL before any secret is
    // written. CREATE_NEW also rejects pre-existing files and reparse points.
    bool
    write_restricted(const std::filesystem::path &path, std::string_view contents) {
      if (contents.size() > std::numeric_limits<DWORD>::max()) return false;
      PSECURITY_DESCRIPTOR descriptor = nullptr;
      constexpr auto sddl = L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;OW)";
      if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &descriptor, nullptr)) {
        return false;
      }
      SECURITY_ATTRIBUTES security { sizeof(security), descriptor, FALSE };
      const auto file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, &security, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
      LocalFree(descriptor);
      if (file == INVALID_HANDLE_VALUE) return false;
      DWORD written = 0;
      const bool ok = WriteFile(file, contents.data(), static_cast<DWORD>(contents.size()), &written, nullptr) &&
                      written == contents.size() && FlushFileBuffers(file);
      const bool closed = CloseHandle(file) != 0;
      if (!ok || !closed) DeleteFileW(path.c_str());
      return ok && closed;
    }
#endif

    bool
    replace(const std::filesystem::path &temporary, const std::filesystem::path &path) {
#ifdef _WIN32
      return MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
      std::error_code error;
      std::filesystem::rename(temporary, path, error);
      return !error;
#endif
    }

    void
    discard(const std::filesystem::path &temporary) {
      std::error_code ignored;
      std::filesystem::remove(temporary, ignored);
    }
  }  // namespace

  bool
  store(const std::filesystem::path &path, std::string_view contents) {
    auto temporary = path;
#ifdef _WIN32
    unsigned char random[16];
    if (RAND_bytes(random, sizeof(random)) != 1) return false;
    constexpr wchar_t hex[] = L"0123456789abcdef";
    std::wstring suffix = L".tmp-";
    for (const auto value : random) {
      suffix += hex[value >> 4];
      suffix += hex[value & 15];
    }
    temporary += suffix;
    if (!write_restricted(temporary, contents)) return false;
#else
    temporary += ".tmp";
    if (!write_all(temporary, contents)) {
      discard(temporary);
      return false;
    }
#endif
    if (!replace(temporary, path)) {
      discard(temporary);
      return false;
    }
    return true;
  }
}  // namespace remote_connect::protected_file
