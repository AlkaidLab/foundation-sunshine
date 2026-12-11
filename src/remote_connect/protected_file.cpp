#include "protected_file.h"

#include <cstddef>
#include <cstring>
#include <limits>
#include <new>
#include <string>
#include <system_error>
#include <vector>

#ifdef _WIN32
  #include <windows.h>
  #include <aclapi.h>
  #include <sddl.h>
  #include <openssl/rand.h>
#else
  #include <algorithm>
  #include <cerrno>
  #include <cstdio>
  #include <fcntl.h>
  #include <sys/random.h>
  #include <sys/stat.h>
  #include <unistd.h>
#endif

namespace remote_connect::protected_file {
  namespace {
#ifndef _WIN32
    bool
    write_all(int file, std::string_view contents) {
      const auto max_write = static_cast<std::size_t>((std::numeric_limits<ssize_t>::max)());
      while (!contents.empty()) {
        const auto written = ::write(file, contents.data(), std::min(contents.size(), max_write));
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) return false;
        contents.remove_prefix(static_cast<std::size_t>(written));
      }
      return true;
    }

    bool
    sync_descriptor(int descriptor) {
      int result;
      do {
        result = ::fsync(descriptor);
      } while (result < 0 && errno == EINTR);
      return result == 0;
    }

    bool
    sync_file(int file) {
#ifdef __APPLE__
      int result;
      do {
        result = ::fcntl(file, F_FULLFSYNC);
      } while (result < 0 && errno == EINTR);
      return result == 0;
#else
      return sync_descriptor(file);
#endif
    }

    bool
    store_posix(const std::filesystem::path &path, std::string_view contents) {
      unsigned char random[16];
      if (::getentropy(random, sizeof(random)) != 0) return false;
      constexpr char hex[] = "0123456789abcdef";
      std::string temporary = ".sunshine-remote-";
      for (const auto value : random) {
        temporary += hex[value >> 4];
        temporary += hex[value & 15];
      }

      const auto parent = path.parent_path();
      const auto filename = path.filename();
      // Anchor temporary creation, publication and the sync to one directory.
      const int directory = ::open(parent.empty() ? "." : parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
      if (directory < 0) return false;

      bool durable = false;
      const int file = ::openat(directory, temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
      if (file >= 0) {
        const bool replaced = write_all(file, contents) && sync_file(file) &&
                              ::renameat(directory, temporary.c_str(), directory, filename.c_str()) == 0;
        if (!replaced) ::unlinkat(directory, temporary.c_str(), 0);
        durable = replaced && sync_descriptor(directory);
#ifdef __APPLE__
        // Flush the drive again after the directory update has been sent to it.
        durable = durable && sync_file(file);
#endif
        const bool closed = ::close(file) == 0;
        durable = durable && closed;
      }
      const bool closed = ::close(directory) == 0;
      return durable && closed;
    }
#endif

#ifdef _WIN32
    std::filesystem::path
    temporary_path(const std::filesystem::path &path) {
      unsigned char random[16];
      if (RAND_bytes(random, sizeof(random)) != 1) return {};
      constexpr wchar_t hex[] = L"0123456789abcdef";
      std::wstring suffix = L".tmp-";
      for (const auto value : random) {
        suffix += hex[value >> 4];
        suffix += hex[value & 15];
      }
      auto result = path;
      result += suffix;
      return result;
    }

    void
    discard_open_file(HANDLE file) {
      FILE_DISPOSITION_INFO disposition {TRUE};
      SetFileInformationByHandle(file, FileDispositionInfo, &disposition, sizeof(disposition));
      CloseHandle(file);
    }

    bool
    has_restricted_dacl(HANDLE file, PSECURITY_DESCRIPTOR expected_descriptor) {
      BOOL present = FALSE;
      BOOL defaulted = FALSE;
      PACL expected = nullptr;
      if (!GetSecurityDescriptorDacl(expected_descriptor, &present, &expected, &defaulted) || !present || !expected) {
        return false;
      }

      PSECURITY_DESCRIPTOR actual_descriptor = nullptr;
      PACL actual = nullptr;
      if (GetSecurityInfo(file, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &actual, nullptr, &actual_descriptor) != ERROR_SUCCESS) {
        return false;
      }
      SECURITY_DESCRIPTOR_CONTROL control = 0;
      DWORD revision = 0;
      const bool matched = actual && GetSecurityDescriptorControl(actual_descriptor, &control, &revision) &&
                           (control & SE_DACL_PROTECTED) && actual->AclSize == expected->AclSize &&
                           std::memcmp(actual, expected, actual->AclSize) == 0;
      LocalFree(actual_descriptor);
      return matched;
    }

    // CREATE_NEW rejects pre-existing paths. Set and verify the DACL before
    // writing, including on volumes where CreateFile may ignore security attributes.
    HANDLE
    create_restricted(const std::filesystem::path &path, const wchar_t *sddl, DWORD access, DWORD share) {
      PSECURITY_DESCRIPTOR descriptor = nullptr;
      if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &descriptor, nullptr)) {
        return INVALID_HANDLE_VALUE;
      }
      SECURITY_ATTRIBUTES security {sizeof(security), descriptor, FALSE};
      const auto file = CreateFileW(path.c_str(), access, share, &security, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
      const bool restricted = file != INVALID_HANDLE_VALUE && has_restricted_dacl(file, descriptor);
      LocalFree(descriptor);
      if (restricted) return file;
      if (file != INVALID_HANDLE_VALUE) discard_open_file(file);
      return INVALID_HANDLE_VALUE;
    }

    bool
    write_contents(HANDLE file, std::string_view contents) {
      if (contents.size() > (std::numeric_limits<DWORD>::max)()) return false;
      DWORD written = 0;
      return WriteFile(file, contents.data(), static_cast<DWORD>(contents.size()), &written, nullptr) &&
             written == contents.size() && FlushFileBuffers(file);
    }

    bool
    write_restricted(const std::filesystem::path &path, std::string_view contents) {
      constexpr auto sddl = L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;OW)";
      const auto file = create_restricted(path, sddl, GENERIC_WRITE | READ_CONTROL | DELETE, 0);
      if (file == INVALID_HANDLE_VALUE) return false;
      if (!write_contents(file, contents)) {
        discard_open_file(file);
        return false;
      }
      return CloseHandle(file) != 0;
    }
    bool
    replace(const std::filesystem::path &temporary, const std::filesystem::path &path) {
      return MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
    }

    void
    discard(const std::filesystem::path &temporary) {
      std::error_code ignored;
      std::filesystem::remove(temporary, ignored);
    }
#endif
  }  // namespace

  bool
  ensure_directory(const std::filesystem::path &path) {
#ifdef _WIN32
    const auto plain_directory = [](const std::filesystem::path &dir) {
      const auto attrs = GetFileAttributesW(dir.c_str());
      return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) &&
             !(attrs & FILE_ATTRIBUTE_REPARSE_POINT);
    };
    if (!plain_directory(path.parent_path())) return false;
    if (!CreateDirectoryW(path.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return false;
    return plain_directory(path);
#else
    if (::mkdir(path.c_str(), 0700) != 0 && errno != EEXIST) return false;
    struct stat status {};
    return ::lstat(path.c_str(), &status) == 0 && S_ISDIR(status.st_mode);
#endif
  }

  bool
  store(const std::filesystem::path &path, std::string_view contents) {
#ifdef _WIN32
    const auto temporary = temporary_path(path);
    if (temporary.empty() || !write_restricted(temporary, contents)) return false;
    if (!replace(temporary, path)) {
      discard(temporary);
      return false;
    }
    return true;
#else
    return store_posix(path, contents);
#endif
  }

#ifdef _WIN32
  void *
  store_locked(const std::filesystem::path &path, std::string_view contents) {
    if (!path.is_absolute()) return nullptr;
    const auto &destination = path.native();
    if (destination.size() > ((std::numeric_limits<DWORD>::max)() - sizeof(FILE_RENAME_INFO)) / sizeof(wchar_t)) {
      return nullptr;
    }
    const auto length = destination.size() * sizeof(wchar_t);
    std::vector<std::byte> buffer(sizeof(FILE_RENAME_INFO) + length);
    auto *rename = new (buffer.data()) FILE_RENAME_INFO {};
    rename->ReplaceIfExists = TRUE;
    rename->FileNameLength = static_cast<DWORD>(length);
    std::memcpy(rename->FileName, destination.data(), length);

    const auto temporary = temporary_path(path);
    if (temporary.empty()) return nullptr;
    // Owner Rights override implicit WRITE_DAC when a non-elevated token
    // belongs to the same account as the owner.
    constexpr auto sddl = L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;RC;;;OW)";
    const auto file = create_restricted(temporary, sddl, GENERIC_READ | GENERIC_WRITE | DELETE, FILE_SHARE_READ);
    if (file == INVALID_HANDLE_VALUE) return nullptr;
    // Rename the last written object while it is still locked. Existing files
    // and their handles retain the old object rather than seeing the new data.
    if (write_contents(file, contents) &&
        SetFileInformationByHandle(file, FileRenameInfo, rename, static_cast<DWORD>(buffer.size()))) {
      return file;
    }
    discard_open_file(file);
    return nullptr;
  }
#endif
}  // namespace remote_connect::protected_file
