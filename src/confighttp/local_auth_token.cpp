/**
 * @file src/confighttp/local_auth_token.cpp
 * @brief Per-process credential file and constant-time matcher.
 *
 * The Windows file DACL follows Microsoft Learn's DACL model: an explicit,
 * protected DACL names SYSTEM, BUILTIN\\Administrators and the active interactive
 * user rather than inheriting an installation-directory default
 * [ds5-ms-acl-20261107] [ds5-ms-set-entries-acl-20261107]. The Windows file is
 * created with that descriptor and replaced atomically using the documented
 * file APIs [ds5-ms-createfilew-20261107] [ds5-ms-movefileexw-20261107]. POSIX
 * files use owner-only mode bits [ds5-posix-chmod-20261107]. The value is
 * compared with OpenSSL's constant-time primitive
 * [ds5-openssl-crypto-memcmp-20261107]. A named pipe was considered, but its
 * documented default grants Everyone read access, so this file uses an
 * explicit DACL instead [ds5-ms-named-pipe-security-20261107].
 */

#include "local_auth_token.h"

#include "src/config.h"
#include "src/crypto.h"
#include "src/file_handler.h"
#include "src/logging.h"
#ifdef _WIN32
  #include "src/platform/windows/misc.h"
#endif
#include "src/utility.h"

#ifdef _WIN32
  #include <aclapi.h>
  #include <windows.h>
  #include <wtsapi32.h>
#else
  #include <cerrno>
  #include <fcntl.h>
  #include <sys/stat.h>
  #include <unistd.h>
#endif

#include <chrono>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <openssl/crypto.h>

namespace confighttp::local_auth_token {
  namespace {
    constexpr auto token_file_name = "local-auth.token";
    constexpr std::size_t token_bytes = 32;

    std::mutex token_mutex;
    std::string current_token;

#ifdef _WIN32
    struct user_identity_t {
      bool system = false;
      std::vector<BYTE> sid;
    };

    std::mutex monitor_mutex;
    HANDLE monitor_wake = nullptr;  // protected by token_mutex; closed after join
    bool monitor_stop = false;
    std::thread monitor_thread;
    user_identity_t current_identity;
    constexpr auto identity_interval = std::chrono::seconds(3);
    std::chrono::steady_clock::time_point confirmed_at;
    std::atomic_uint64_t session_generation {0};
    std::uint64_t confirmed_generation = 0;
#endif

    std::filesystem::path
    token_path() {
      const auto configured = file_handler::path_from_utf8(config::sunshine.config_file);
      if (configured.has_parent_path()) {
        return configured.parent_path() / token_file_name;
      }
      return std::filesystem::current_path() / token_file_name;
    }

    std::filesystem::path
    temporary_path(const std::filesystem::path &path) {
      const auto suffix = util::hex_vec(crypto::rand(16));
      return path.parent_path() / (path.filename().string() + ".tmp-" + suffix);
    }

#ifdef _WIN32
    struct security_material_t {
      PSECURITY_DESCRIPTOR descriptor = nullptr;
      std::vector<BYTE> system_sid_storage;
      std::vector<BYTE> administrators_sid_storage;
      std::vector<BYTE> user_sid_storage;
      PSID system_sid = nullptr;
      PSID administrators_sid = nullptr;
      PSID user_sid = nullptr;
      PACL acl = nullptr;

      security_material_t() = default;
      security_material_t(const security_material_t &) = delete;
      security_material_t &
      operator=(const security_material_t &) = delete;

      ~security_material_t() {
        if (acl) LocalFree(acl);
        if (descriptor) LocalFree(descriptor);
      }
    };

    bool
    make_well_known_sid(WELL_KNOWN_SID_TYPE type, std::vector<BYTE> &storage, PSID &sid) {
      DWORD size = 0;
      CreateWellKnownSid(type, nullptr, nullptr, &size);
      if (size == 0 || GetLastError() != ERROR_INSUFFICIENT_BUFFER) return false;
      storage.resize(size);
      sid = storage.data();
      return CreateWellKnownSid(type, nullptr, sid, &size) != FALSE;
    }

    bool
    sid_from_token(HANDLE token, std::vector<BYTE> &storage) {
      DWORD size = 0;
      GetTokenInformation(token, TokenUser, nullptr, 0, &size);
      if (size == 0 || GetLastError() != ERROR_INSUFFICIENT_BUFFER) return false;
      std::vector<BYTE> token_data(size);
      if (!GetTokenInformation(token, TokenUser, token_data.data(), size, &size)) return false;
      const auto *user = reinterpret_cast<const TOKEN_USER *>(token_data.data());
      const DWORD sid_size = GetLengthSid(user->User.Sid);
      storage.resize(sid_size);
      std::memcpy(storage.data(), user->User.Sid, sid_size);
      return IsValidSid(storage.data()) != FALSE;
    }

    bool
    query_user_identity(user_identity_t &identity) {
      // The GUI may run in a different session from a SYSTEM capture process.
      // Resolve its interactive user through WTS; user-mode uses its own SID
      // [ds5-ms-wts-active-20261107] [ds5-ms-wts-query-20261107]
      // [ds5-ms-token-user-20261107].
      HANDLE token = nullptr;
      if (!platf::query_local_credential_owner(identity.system, token)) return false;
      if (!token) return identity.system;  // confirmed sign-in screen: SYSTEM/admin ACL

      const bool ok = sid_from_token(token, identity.sid);
      CloseHandle(token);
      return ok;
    }

    bool
    make_security_material(security_material_t &material, const user_identity_t &identity) {
      if (!make_well_known_sid(WinLocalSystemSid, material.system_sid_storage, material.system_sid) ||
          !make_well_known_sid(WinBuiltinAdministratorsSid,
            material.administrators_sid_storage,
            material.administrators_sid)) {
        return false;
      }
      if (!identity.sid.empty()) {
        material.user_sid_storage = identity.sid;
        material.user_sid = material.user_sid_storage.data();
      }

      std::vector<EXPLICIT_ACCESSW> entries;
      const auto add_entry = [&entries](PSID sid, DWORD permissions) {
        EXPLICIT_ACCESSW entry {};
        entry.grfAccessPermissions = permissions;
        entry.grfAccessMode = SET_ACCESS;
        entry.grfInheritance = NO_INHERITANCE;
        entry.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        entry.Trustee.ptstrName = reinterpret_cast<LPWSTR>(sid);
        entries.push_back(entry);
      };
      add_entry(material.system_sid, GENERIC_ALL);
      add_entry(material.administrators_sid, GENERIC_READ);
      if (material.user_sid && !EqualSid(material.user_sid, material.administrators_sid)) {
        add_entry(material.user_sid, GENERIC_READ);
      }

      if (SetEntriesInAclW(static_cast<ULONG>(entries.size()), entries.data(), nullptr, &material.acl) != ERROR_SUCCESS) {
        return false;
      }

      material.descriptor = LocalAlloc(LPTR, SECURITY_DESCRIPTOR_MIN_LENGTH);
      if (!material.descriptor ||
          !InitializeSecurityDescriptor(material.descriptor, SECURITY_DESCRIPTOR_REVISION) ||
          !SetSecurityDescriptorDacl(material.descriptor, TRUE, material.acl, FALSE)) {
        return false;
      }

      if (!SetSecurityDescriptorControl(material.descriptor, SE_DACL_PROTECTED, SE_DACL_PROTECTED)) {
        return false;
      }
      return true;
    }

    bool
    write_token_file(const std::filesystem::path &path, const std::string &token, const user_identity_t &identity) {
      security_material_t material;
      if (!make_security_material(material, identity)) {
        BOOST_LOG(error) << "Could not create local Web UI token security descriptor";
        return false;
      }

      SECURITY_ATTRIBUTES attributes {
        sizeof(SECURITY_ATTRIBUTES),
        material.descriptor,
        FALSE,
      };
      const auto temporary = temporary_path(path);
      const auto handle = CreateFileW(temporary.c_str(),
        GENERIC_WRITE,
        0,
        &attributes,
        CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
      if (handle == INVALID_HANDLE_VALUE) {
        return false;
      }

      DWORD written = 0;
      const auto write_ok = WriteFile(handle,
                              token.data(),
                              static_cast<DWORD>(token.size()),
                              &written,
                              nullptr) &&
                            written == token.size() &&
                            FlushFileBuffers(handle);
      CloseHandle(handle);
      if (!write_ok ||
          !MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temporary.c_str());
        return false;
      }
      return true;
    }
#else
    bool
    write_token_file(const std::filesystem::path &path, const std::string &token) {
      const auto temporary = temporary_path(path);
      const int fd = ::open(temporary.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, S_IRUSR | S_IWUSR);
      if (fd < 0) return false;
      std::size_t offset = 0;
      while (offset < token.size()) {
        const auto count = ::write(fd, token.data() + offset, token.size() - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        offset += static_cast<std::size_t>(count);
      }
      if (::close(fd) != 0 || offset != token.size()) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        return false;
      }

      std::error_code rename_error;
      std::filesystem::rename(temporary, path, rename_error);
      if (rename_error) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        return false;
      }
      return true;
    }
#endif
  }  // namespace

#ifdef _WIN32
  namespace {
    bool
    same_identity(const user_identity_t &left, const user_identity_t &right) {
      return left.system == right.system && left.sid == right.sid;
    }

    bool
    rotate_token_locked(const user_identity_t &identity) {
      const auto random = crypto::rand(token_bytes);
      if (random.size() != token_bytes) return false;
      const auto token = util::hex_vec(random);
      const auto path = token_path();
      std::error_code directory_error;
      std::filesystem::create_directories(path.parent_path(), directory_error);
      if (directory_error || !write_token_file(path, token, identity)) return false;
      current_identity = identity;
      current_token = token;
      return true;
    }

    // token_mutex serializes identity checks, publication and authentication.
    bool
    refresh_identity_locked() {
      const auto generation = session_generation.load();
      const auto started = std::chrono::steady_clock::now();
      user_identity_t identity;
      if (!query_user_identity(identity)) {
        if (!current_token.empty()) BOOST_LOG(warning) << "Local Web UI identity could not be confirmed; revoking local access";
        current_token.clear();
        return false;
      }
      if (generation != session_generation.load()) return false;
      if (current_token.empty() || !same_identity(identity, current_identity)) {
        current_token.clear();
        if (!rotate_token_locked(identity)) return false;
      }
      confirmed_at = started;
      confirmed_generation = generation;
      return generation == session_generation.load();
    }

    LRESULT CALLBACK
    token_window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
      if (message == WM_WTSSESSION_CHANGE) {
        ++session_generation;
        return 0;
      }
      return DefWindowProcW(window, message, wparam, lparam);
    }

    void
    monitor_identity(HANDLE wake) {
      WNDCLASSW wc {};
      wc.lpfnWndProc = token_window_proc;
      wc.hInstance = GetModuleHandleW(nullptr);
      wc.lpszClassName = L"SunshineLocalCredentialMonitor";
      ATOM atom = 0;
      HWND window = nullptr;
      bool subscribed = false;
      auto cleanup = util::fail_guard([&] {
        if (subscribed) WTSUnRegisterSessionNotification(window);
        if (window) DestroyWindow(window);
        if (atom) UnregisterClassW(wc.lpszClassName, wc.hInstance);
      });
      bool check = true;
      for (;;) {
        if (!atom) atom = RegisterClassW(&wc);
        if (!window && atom) window = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
        if (window && !subscribed) subscribed = WTSRegisterSessionNotification(window, NOTIFY_FOR_ALL_SESSIONS) != FALSE;
        DWORD timeout = INFINITE;
        {
          std::lock_guard lock(token_mutex);
          if (monitor_stop) return;
          if (check || current_token.empty() || confirmed_generation != session_generation.load()) refresh_identity_locked();
          if (!current_token.empty() && !current_identity.system) return;
          if (!subscribed || current_token.empty()) timeout = static_cast<DWORD>(std::chrono::milliseconds(identity_interval).count());
        }
        const auto result = MsgWaitForMultipleObjectsEx(1, &wake, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        check = result == WAIT_TIMEOUT || result == WAIT_OBJECT_0;
        if (result == WAIT_FAILED) {
          BOOST_LOG(error) << "Local credential notification wait failed: " << GetLastError();
          if (WaitForSingleObject(wake, 3000) == WAIT_FAILED) return;
          check = true;
        }
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
      }
    }
  }  // namespace
#endif

  bool
  initialize() {
    std::lock_guard lock(token_mutex);
#ifdef _WIN32
    monitor_stop = false;
    current_token.clear();
    return refresh_identity_locked();
#else
    const auto random = crypto::rand(token_bytes);
    if (random.size() != token_bytes) {
      current_token.clear();
      BOOST_LOG(error) << "Could not generate the local Web UI token";
      return false;
    }

    const auto token = util::hex_vec(random);
    const auto path = token_path();
    std::error_code directory_error;
    std::filesystem::create_directories(path.parent_path(), directory_error);
    if (directory_error || !write_token_file(path, token)) {
      current_token.clear();
      BOOST_LOG(error) << "Could not publish the local Web UI token file";
      return false;
    }

    current_token = token;
    return true;
#endif
  }

  bool
  write_restricted_file(const std::filesystem::path &path, const std::string_view contents) {
    if (path.empty()) return false;
#ifdef _WIN32
    user_identity_t identity;
    if (!query_user_identity(identity)) return false;
    return write_token_file(path, std::string { contents }, identity);
#else
    return write_token_file(path, std::string { contents });
#endif
  }

  void
  start_monitor() {
#ifdef _WIN32
    std::lock_guard lock(monitor_mutex);
    if (monitor_thread.joinable()) return;
    std::lock_guard state_lock(token_mutex);
    if (monitor_stop || (!current_token.empty() && !current_identity.system)) return;
    monitor_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!monitor_wake) {
      current_token.clear();
      BOOST_LOG(error) << "Unable to start local credential monitor: " << GetLastError();
      return;
    }
    monitor_thread = std::thread(monitor_identity, monitor_wake);
#endif
  }

  void
  stop_monitor() {
#ifdef _WIN32
    std::lock_guard lifecycle_lock(monitor_mutex);
    {
      std::lock_guard lock(token_mutex);
      monitor_stop = true;
      current_token.clear();
      if (monitor_wake) SetEvent(monitor_wake);
    }
    if (monitor_thread.joinable()) monitor_thread.join();
    std::lock_guard lock(token_mutex);
    if (monitor_wake) CloseHandle(monitor_wake);
    monitor_wake = nullptr;
#endif
  }

  bool
  matches(const std::string_view candidate) {
    std::lock_guard lock(token_mutex);
    const auto equal = [&] {
      return !current_token.empty() && candidate.size() == current_token.size() &&
             CRYPTO_memcmp(candidate.data(), current_token.data(), current_token.size()) == 0;
    };
#ifdef _WIN32
    if (monitor_stop || !equal()) return false;
    if (!current_identity.system || (confirmed_generation == session_generation.load() &&
          std::chrono::steady_clock::now() - confirmed_at < identity_interval)) return true;
    if (!refresh_identity_locked()) {
      if (monitor_wake) SetEvent(monitor_wake);
      return false;
    }
#endif
    return equal();
  }
}  // namespace confighttp::local_auth_token
