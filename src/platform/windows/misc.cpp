/**
 * @file src/platform/windows/misc.cpp
 * @brief Miscellaneous definitions for Windows.
 */
#include <csignal>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <limits>
#include <set>
#include <sstream>
#include <vector>

#include <atomic>
#include <chrono>
#include <mutex>

#include <boost/algorithm/string.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/process/v1.hpp>
#include <boost/program_options/parsers.hpp>

// prevent clang format from "optimizing" the header include order
// clang-format off
#include <dwmapi.h>
#include <iphlpapi.h>
#include <iterator>
#include <powrprof.h>
#include <timeapi.h>
#include <userenv.h>
#include <winsock2.h>
#include <windows.h>
#include <winuser.h>
#include <wlanapi.h>
#include <ws2tcpip.h>
#include <wtsapi32.h>
#include <sddl.h>
// clang-format on

// Boost overrides NTDDI_VERSION, so we re-override it here
#undef NTDDI_VERSION
#define NTDDI_VERSION NTDDI_WIN10
#include <Shlwapi.h>

#include "src/remote_connect/windows_service_job.h"
#include "misc.h"

#include "src/config.h"
#include "src/entry_handler.h"
#include "src/globals.h"
#include "src/logging.h"
#include "src/platform/common.h"
#include "src/platform/run_command.h"
#include "src/restart_reason.h"
#include "src/utility.h"
#include "tools/sunshinesvc_lifecycle.h"
#include <iterator>

#include "nvprefs/nvprefs_interface.h"

// UDP_SEND_MSG_SIZE was added in the Windows 10 20H1 SDK
#ifndef UDP_SEND_MSG_SIZE
  #define UDP_SEND_MSG_SIZE 2
#endif

// PROC_THREAD_ATTRIBUTE_JOB_LIST is currently missing from MinGW headers
#ifndef PROC_THREAD_ATTRIBUTE_JOB_LIST
  #define PROC_THREAD_ATTRIBUTE_JOB_LIST ProcThreadAttributeValue(13, FALSE, TRUE, FALSE)
#endif

#include <qos2.h>

#ifndef WLAN_API_MAKE_VERSION
  #define WLAN_API_MAKE_VERSION(_major, _minor) (((DWORD) (_minor)) << 16 | (_major))
#endif

#include <winternl.h>
extern "C" {
NTSTATUS NTAPI
NtSetTimerResolution(ULONG DesiredResolution, BOOLEAN SetResolution, PULONG CurrentResolution);
}

namespace {

  std::atomic<bool> used_nt_set_timer_resolution = false;
  std::atomic<std::int64_t> last_no_active_user_session_log_ms { 0 };
  constexpr std::int64_t no_active_user_session_log_interval_ms = 30'000;

  void
  log_no_active_user_session() {
    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch())
                          .count();
    auto last_log_ms = last_no_active_user_session_log_ms.load(std::memory_order_relaxed);
    if ((last_log_ms == 0 || now_ms - last_log_ms >= no_active_user_session_log_interval_ms) &&
        last_no_active_user_session_log_ms.compare_exchange_strong(last_log_ms, now_ms)) {
      BOOST_LOG(debug) << "There isn't an active user session, therefore it is not possible to execute commands under the user's profile.";
    }
  }

  bool
  nt_set_timer_resolution_max() {
    ULONG minimum, maximum, current;
    if (!NT_SUCCESS(NtQueryTimerResolution(&minimum, &maximum, &current)) ||
        !NT_SUCCESS(NtSetTimerResolution(maximum, TRUE, &current))) {
      return false;
    }
    return true;
  }

  bool
  nt_set_timer_resolution_min() {
    ULONG minimum, maximum, current;
    if (!NT_SUCCESS(NtQueryTimerResolution(&minimum, &maximum, &current)) ||
        !NT_SUCCESS(NtSetTimerResolution(minimum, TRUE, &current))) {
      return false;
    }
    return true;
  }

}  // namespace

namespace bp = boost::process::v1;

using namespace std::literals;
namespace platf {
  using adapteraddrs_t = util::c_ptr<IP_ADAPTER_ADDRESSES>;

  bool enabled_mouse_keys = false;
  MOUSEKEYS previous_mouse_keys_state;

  // Away Mode state tracking
  std::atomic<bool> away_mode_active = false;

  HANDLE qos_handle = nullptr;

  decltype(QOSCreateHandle) *fn_QOSCreateHandle = nullptr;
  decltype(QOSAddSocketToFlow) *fn_QOSAddSocketToFlow = nullptr;
  decltype(QOSRemoveSocketFromFlow) *fn_QOSRemoveSocketFromFlow = nullptr;

  HANDLE wlan_handle = nullptr;

  decltype(WlanOpenHandle) *fn_WlanOpenHandle = nullptr;
  decltype(WlanCloseHandle) *fn_WlanCloseHandle = nullptr;
  decltype(WlanFreeMemory) *fn_WlanFreeMemory = nullptr;
  decltype(WlanEnumInterfaces) *fn_WlanEnumInterfaces = nullptr;
  decltype(WlanSetInterface) *fn_WlanSetInterface = nullptr;

  std::filesystem::path
  appdata() {
    WCHAR sunshine_path[MAX_PATH];
    GetModuleFileNameW(NULL, sunshine_path, _countof(sunshine_path));
    return std::filesystem::path { sunshine_path }.remove_filename() / L"config"sv;
  }

  std::string
  from_sockaddr(const sockaddr *const socket_address) {
    char data[INET6_ADDRSTRLEN] = {};

    auto family = socket_address->sa_family;
    if (family == AF_INET6) {
      inet_ntop(AF_INET6, &((sockaddr_in6 *) socket_address)->sin6_addr, data, INET6_ADDRSTRLEN);
    }
    else if (family == AF_INET) {
      inet_ntop(AF_INET, &((sockaddr_in *) socket_address)->sin_addr, data, INET_ADDRSTRLEN);
    }

    return std::string { data };
  }

  std::pair<std::uint16_t, std::string>
  from_sockaddr_ex(const sockaddr *const ip_addr) {
    char data[INET6_ADDRSTRLEN] = {};

    auto family = ip_addr->sa_family;
    std::uint16_t port = 0;
    if (family == AF_INET6) {
      inet_ntop(AF_INET6, &((sockaddr_in6 *) ip_addr)->sin6_addr, data, INET6_ADDRSTRLEN);
      port = ((sockaddr_in6 *) ip_addr)->sin6_port;
    }
    else if (family == AF_INET) {
      inet_ntop(AF_INET, &((sockaddr_in *) ip_addr)->sin_addr, data, INET_ADDRSTRLEN);
      port = ((sockaddr_in *) ip_addr)->sin_port;
    }

    return { port, std::string { data } };
  }

  adapteraddrs_t
  get_adapteraddrs() {
    adapteraddrs_t info { nullptr };
    ULONG size = 0;

    while (GetAdaptersAddresses(AF_UNSPEC, 0, nullptr, info.get(), &size) == ERROR_BUFFER_OVERFLOW) {
      info.reset((PIP_ADAPTER_ADDRESSES) malloc(size));
    }

    return info;
  }

  std::string
  get_mac_address(const std::string_view &address) {
    adapteraddrs_t info = get_adapteraddrs();
    for (auto adapter_pos = info.get(); adapter_pos != nullptr; adapter_pos = adapter_pos->Next) {
      for (auto addr_pos = adapter_pos->FirstUnicastAddress; addr_pos != nullptr; addr_pos = addr_pos->Next) {
        if (adapter_pos->PhysicalAddressLength != 0 && address == from_sockaddr(addr_pos->Address.lpSockaddr)) {
          std::stringstream mac_addr;
          mac_addr << std::hex;
          for (int i = 0; i < adapter_pos->PhysicalAddressLength; i++) {
            if (i > 0) {
              mac_addr << ':';
            }
            mac_addr << std::setw(2) << std::setfill('0') << (int) adapter_pos->PhysicalAddress[i];
          }
          return mac_addr.str();
        }
      }
    }
    BOOST_LOG(warning) << "Unable to find MAC address for "sv << address;
    return "00:00:00:00:00:00"s;
  }

  HDESK
  syncThreadDesktop() {
    auto hDesk = OpenInputDesktop(DF_ALLOWOTHERACCOUNTHOOK, FALSE, GENERIC_ALL);
    if (!hDesk) {
      auto err = GetLastError();
      BOOST_LOG(error) << "Failed to Open Input Desktop [0x"sv << util::hex(err).to_string_view() << ']';

      return nullptr;
    }

    if (!SetThreadDesktop(hDesk)) {
      auto err = GetLastError();
      // Error 0xAA (ERROR_BUSY) can occur when a virtual display is being created
      // This is not a critical error, so we just log it as a warning
      if (err == ERROR_BUSY) {
        BOOST_LOG(warning) << "Failed to sync desktop to thread [0x"sv << util::hex(err).to_string_view() << "] - desktop is busy, retrying later";
      }
      else {
        BOOST_LOG(error) << "Failed to sync desktop to thread [0x"sv << util::hex(err).to_string_view() << ']';
      }
    }

    CloseDesktop(hDesk);

    return hDesk;
  }

  void
  print_status(const std::string_view &prefix, HRESULT status) {
    // FormatMessageW returns UTF-16 from the system message table. The ANSI
    // form returned the text in the process code page, which is not UTF-8 on a
    // Chinese Windows and made the log line unreadable in the viewer.
    BOOST_LOG(error) << prefix << ": "sv << format_message_utf8(static_cast<DWORD>(status));
  }

  bool
  IsUserAdmin(HANDLE user_token) {
    WINBOOL ret;
    SID_IDENTIFIER_AUTHORITY NtAuthority = SECURITY_NT_AUTHORITY;
    PSID AdministratorsGroup;
    ret = AllocateAndInitializeSid(
      &NtAuthority,
      2,
      SECURITY_BUILTIN_DOMAIN_RID,
      DOMAIN_ALIAS_RID_ADMINS,
      0, 0, 0, 0, 0, 0,
      &AdministratorsGroup);
    if (ret) {
      if (!CheckTokenMembership(user_token, AdministratorsGroup, &ret)) {
        // Capture the error before the log statement. BOOST_LOG allocates and formats
        // the record internally, which resets the thread's last-error value before it
        // is finally streamed, so reading GetLastError() inline always reported 0.
        const DWORD last_error = GetLastError();
        ret = false;
        BOOST_LOG(error) << "Failed to verify token membership for administrative access: " << last_error;
      }
      FreeSid(AdministratorsGroup);
    }
    else {
      const DWORD last_error = GetLastError();
      BOOST_LOG(error) << "Unable to allocate SID to check administrative access: " << last_error;
    }

    return ret;
  }

  /**
   * @brief Find the interactive session of the signed-in user.
   * @return The session ID, or `0xFFFFFFFF` when no active user session exists.
   * The physical console is preferred while it has a signed-in user; when it
   * does not (for example while the user works over RDP), the first active RDP
   * session and then any active session with a user is used, mirroring the
   * session choice of the sunshinesvc launcher.
   */
  struct user_session_selection_t {
    DWORD session_id;
    bool query_failed;
  };

  user_session_selection_t
  find_active_user_session_id() {
    constexpr DWORD invalid_session_id = 0xFFFFFFFF;
    const auto console_session_id = WTSGetActiveConsoleSessionId();

    PWTS_SESSION_INFOW session_info = nullptr;
    DWORD session_count = 0;
    if (!WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &session_info, &session_count)) {
      return { invalid_session_id, true };
    }

    DWORD active_rdp_session_id = invalid_session_id;
    DWORD active_user_session_id = invalid_session_id;
    for (DWORD index = 0; index < session_count; ++index) {
      const auto &session = session_info[index];
      if (session.State != WTSActive) {
        continue;
      }

      LPWSTR username = nullptr;
      DWORD bytes_returned = 0;
      const bool user_query_succeeded = WTSQuerySessionInformationW(
        WTS_CURRENT_SERVER_HANDLE,
        session.SessionId,
        WTSUserName,
        &username,
        &bytes_returned);
      const bool has_user = user_query_succeeded &&
                            username != nullptr &&
                            username[0] != L'\0';
      if (username != nullptr) {
        WTSFreeMemory(username);
      }
      if (!user_query_succeeded) {
        WTSFreeMemory(session_info);
        return { invalid_session_id, true };
      }
      if (!has_user) {
        continue;
      }

      // If the physical console itself has an active user, keep preferring it.
      if (session.SessionId == console_session_id) {
        const auto selected_session_id = session.SessionId;
        WTSFreeMemory(session_info);
        return { selected_session_id, false };
      }

      LPWSTR protocol = nullptr;
      bytes_returned = 0;
      USHORT protocol_type = 0;
      if (WTSQuerySessionInformationW(
            WTS_CURRENT_SERVER_HANDLE,
            session.SessionId,
            WTSClientProtocolType,
            &protocol,
            &bytes_returned)) {
        if (protocol != nullptr && bytes_returned >= sizeof(protocol_type)) {
          protocol_type = *reinterpret_cast<USHORT *>(protocol);
        }
        if (protocol != nullptr) {
          WTSFreeMemory(protocol);
        }
      }

      if (protocol_type == 2 && active_rdp_session_id == invalid_session_id) {
        active_rdp_session_id = session.SessionId;
      }
      if (active_user_session_id == invalid_session_id) {
        active_user_session_id = session.SessionId;
      }
    }

    WTSFreeMemory(session_info);
    if (active_rdp_session_id != invalid_session_id) {
      return { active_rdp_session_id, false };
    }
    return { active_user_session_id, false };
  }

  static HANDLE
  retrieve_user_token(bool elevated, config_session_binding::user_token_purpose_e purpose) {
    constexpr DWORD invalid_session_id = 0xFFFFFFFF;
    HANDLE userToken;
    TOKEN_ELEVATION_TYPE elevationType;
    DWORD dwSize;

    // The capture policy applies to launched applications. The GUI credential
    // instead follows the active interactive user, even when Core is in the
    // physical console session.
    DWORD session_id = invalid_session_id;
    if (purpose == config_session_binding::user_token_purpose_e::capture &&
        config::sunshine.session_binding == config_session_binding::mode_e::console) {
      session_id = config_session_binding::user_token_session(purpose, config::sunshine.session_binding,
        WTSGetActiveConsoleSessionId(), invalid_session_id);
    }
    else {
      const auto selection = find_active_user_session_id();
      if (selection.query_failed) {
        return nullptr;
      }
      session_id = config_session_binding::user_token_session(purpose, config::sunshine.session_binding,
        WTSGetActiveConsoleSessionId(), selection.session_id);
    }
    if (invalid_session_id == session_id) {
      // No active user session is expected while Windows is at the sign-in
      // screen. Keep the diagnostic useful without logging every retry.
      log_no_active_user_session();
      return nullptr;
    }

    // Get the user token for the active user session
    if (!WTSQueryUserToken(session_id, &userToken)) {
      BOOST_LOG(debug) << "QueryUserToken failed for session " << session_id << ", this would prevent commands from launching under the users profile.";
      return nullptr;
    }

    // We need to know if this is an elevated token or not.
    // Get the elevation type of the user token
    // Elevation - Default: User is not an admin, UAC enabled/disabled does not matter.
    // Elevation - Limited: User is an admin, has UAC enabled.
    // Elevation - Full:    User is an admin, has UAC disabled.
    if (!GetTokenInformation(userToken, TokenElevationType, &elevationType, sizeof(TOKEN_ELEVATION_TYPE), &dwSize)) {
      // Capture before logging: BOOST_LOG may reset the thread's last-error value.
      const DWORD last_error = GetLastError();
      BOOST_LOG(debug) << "Retrieving token information failed: " << last_error;
      CloseHandle(userToken);
      return nullptr;
    }

    // User is currently not an administrator
    // The documentation for this scenario is conflicting, so we'll double check to see if user is actually an admin.
    if (elevated && (elevationType == TokenElevationTypeDefault && !IsUserAdmin(userToken))) {
      // We don't have to strip the token or do anything here, but let's give the user a warning so they're aware what is happening.
      BOOST_LOG(warning) << "This command requires elevation and the current user account logged in does not have administrator rights. "
                         << "For security reasons Sunshine will retain the same access level as the current user and will not elevate it.";
    }

    // User has a limited token, this means they have UAC enabled and is an Administrator
    if (elevated && elevationType == TokenElevationTypeLimited) {
      TOKEN_LINKED_TOKEN linkedToken;
      // Retrieve the administrator token that is linked to the limited token
      if (!GetTokenInformation(userToken, TokenLinkedToken, reinterpret_cast<void *>(&linkedToken), sizeof(TOKEN_LINKED_TOKEN), &dwSize)) {
        // If the retrieval failed, log an error message and return null
        // Capture before logging: BOOST_LOG may reset the thread's last-error value.
        const DWORD last_error = GetLastError();
        BOOST_LOG(error) << "Retrieving linked token information failed: " << last_error;
        CloseHandle(userToken);

        // There is no scenario where this should be hit, except for an actual error.
        return nullptr;
      }

      // Since we need the elevated token, we'll replace it with their administrative token.
      CloseHandle(userToken);
      userToken = linkedToken.LinkedToken;
    }

    // We don't need to do anything for TokenElevationTypeFull users here, because they're already elevated.
    return userToken;
  }

  HANDLE
  retrieve_users_token(bool elevated) {
    return retrieve_user_token(elevated, config_session_binding::user_token_purpose_e::capture);
  }

  HANDLE
  retrieve_interactive_users_token(bool elevated) {
    return retrieve_user_token(elevated, config_session_binding::user_token_purpose_e::gui);
  }

  bool
  query_local_credential_owner(bool &system, HANDLE &token) {
    token = nullptr;
    HANDLE process_token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &process_token)) return false;
    alignas(TOKEN_USER) BYTE buffer[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD size;
    if (!GetTokenInformation(process_token, TokenUser, buffer, sizeof(buffer), &size)) {
      CloseHandle(process_token);
      return false;
    }
    system = IsWellKnownSid(reinterpret_cast<TOKEN_USER *>(buffer)->User.Sid, WinLocalSystemSid);
    if (!system) {
      token = process_token;
      return true;
    }
    CloseHandle(process_token);
    const auto selection = find_active_user_session_id();
    if (selection.query_failed) return false;
    if (selection.session_id == 0xffffffffu) return true;
    return WTSQueryUserToken(selection.session_id, &token) != FALSE;
  }

  std::wstring
  user_wallpaper_setting(std::wstring &owner) {
    owner.clear();
    bool system = false;
    HANDLE token = nullptr;
    if (!query_local_credential_owner(system, token) || !token) return {};
    const auto close = util::fail_guard([&]() { CloseHandle(token); });
    alignas(TOKEN_USER) BYTE buffer[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD size = 0;
    if (!GetTokenInformation(token, TokenUser, buffer, sizeof(buffer), &size)) return {};
    LPWSTR sid = nullptr;
    if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER *>(buffer)->User.Sid, &sid)) return {};
    const auto free_sid = util::fail_guard([&]() { LocalFree(sid); });
    owner = sid;
    const auto key = owner + L"\\Control Panel\\Desktop";
    wchar_t path[MAX_PATH] {};
    size = sizeof(path);
    if (RegGetValueW(HKEY_USERS, key.c_str(), L"Wallpaper", RRF_RT_REG_SZ, nullptr, path, &size) != ERROR_SUCCESS) return {};
    // Do not probe network paths on behalf of an asset request.
    if (path[1] != L':' || path[2] != L'\\') return {};
    wchar_t drive[] { path[0], L':', L'\\', 0 };
    if (GetDriveTypeW(drive) != DRIVE_FIXED) return {};
    return path;
  }

  bool
  merge_user_environment_block(bp::environment &env, HANDLE shell_token) {
    // Get the target user's environment block
    PVOID env_block;
    if (!CreateEnvironmentBlock(&env_block, shell_token, FALSE)) {
      return false;
    }

    // Parse the environment block and populate env
    for (auto c = (PWCHAR) env_block; *c != UNICODE_NULL; c += wcslen(c) + 1) {
      // Environment variable entries end with a null-terminator, so std::wstring() will get an entire entry.
      std::string env_tuple = to_utf8(std::wstring { c });
      std::string env_name = env_tuple.substr(0, env_tuple.find('='));
      std::string env_val = env_tuple.substr(env_tuple.find('=') + 1);

      // Perform a case-insensitive search to see if this variable name already exists
      auto itr = std::find_if(env.cbegin(), env.cend(),
        [&](const auto &e) { return boost::iequals(e.get_name(), env_name); });
      if (itr != env.cend()) {
        // Use this existing name if it is already present to ensure we merge properly
        env_name = itr->get_name();
      }

      // For the PATH variable, we will merge the values together
      if (boost::iequals(env_name, "PATH")) {
        env[env_name] = env_val + ";" + env[env_name].to_string();
      }
      else {
        // Other variables will be superseded by those in the user's environment block
        env[env_name] = env_val;
      }
    }

    DestroyEnvironmentBlock(env_block);
    return true;
  }

  /**
   * @brief Check if the current process is running with system-level privileges.
   * @return `true` if the current process has system-level privileges, `false` otherwise.
   */
  bool
  is_running_as_system() {
    BOOL ret;
    PSID SystemSid;
    DWORD dwSize = SECURITY_MAX_SID_SIZE;

    // Allocate memory for the SID structure
    SystemSid = LocalAlloc(LMEM_FIXED, dwSize);
    if (SystemSid == nullptr) {
      // Capture before logging: BOOST_LOG may reset the thread's last-error value.
      const DWORD last_error = GetLastError();
      BOOST_LOG(error) << "Failed to allocate memory for the SID structure: " << last_error;
      return false;
    }

    // Create a SID for the local system account
    ret = CreateWellKnownSid(WinLocalSystemSid, nullptr, SystemSid, &dwSize);
    if (ret) {
      // Check if the current process token contains this SID
      if (!CheckTokenMembership(nullptr, SystemSid, &ret)) {
        const DWORD last_error = GetLastError();
        BOOST_LOG(error) << "Failed to check token membership: " << last_error;
        ret = false;
      }
    }
    else {
      const DWORD last_error = GetLastError();
      BOOST_LOG(error) << "Failed to create a SID for the local system account. This may happen if the system is out of memory or if the SID buffer is too small: " << last_error;
    }

    // Free the memory allocated for the SID structure
    LocalFree(SystemSid);
    return ret;
  }

  namespace {
    /**
     * @brief 将 GetProductInfo 返回的 SKU 映射为常见的版本名称。
     * @return 版本名称；未知 SKU 返回空字符串。
     */
    std::string
    windows_edition_name(DWORD product_type, bool is_workstation) {
      switch (product_type) {
        case PRODUCT_CORE:
        case PRODUCT_HOME_BASIC:
          return "Home";
        case PRODUCT_CORE_N:
          return "Home N";
        case PRODUCT_CORE_SINGLELANGUAGE:
          return "Home Single Language";
        case PRODUCT_CORE_COUNTRYSPECIFIC:
          return "Home China";
        case PRODUCT_HOME_PREMIUM:
          return "Home Premium";
        case PRODUCT_PROFESSIONAL:
        case PRODUCT_PROFESSIONAL_N:
          return "Pro";
        case PRODUCT_EDUCATION:
        case PRODUCT_EDUCATION_N:
          return "Education";
        case PRODUCT_ENTERPRISE:
        case PRODUCT_ENTERPRISE_N:
          return "Enterprise";
        case PRODUCT_ENTERPRISE_S:
        case PRODUCT_ENTERPRISE_S_N:
          return "Enterprise LTSC";
        case PRODUCT_ULTIMATE:
          return "Ultimate";
        default:
          break;
      }
      if (is_workstation) {
        return {};
      }
      switch (product_type) {
        case PRODUCT_STANDARD_SERVER:
        case PRODUCT_STANDARD_SERVER_CORE:
          return "Standard";
        case PRODUCT_DATACENTER_SERVER:
        case PRODUCT_DATACENTER_SERVER_CORE:
          return "Datacenter";
        case PRODUCT_SERVER_FOUNDATION:
          return "Foundation";
        default:
          return {};
      }
    }
  }  // namespace

  namespace {
    // Registers the failure logging of the text encoding helpers (text_encoding.cpp).
    [[maybe_unused]] const bool text_encoding_logging_installed = [] {
      text_encoding_failure_hook = [](const char *what, DWORD winerr) {
        BOOST_LOG(error) << what << ": "sv << winerr;
      };
      return true;
    }();
  }  // namespace

  std::string
  windows_version() {
    using rtl_get_version_fn = LONG(WINAPI *)(OSVERSIONINFOEXW *);

    const auto ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto rtl_get_version = ntdll == nullptr ? nullptr : reinterpret_cast<rtl_get_version_fn>(GetProcAddress(ntdll, "RtlGetVersion"));
    if (rtl_get_version == nullptr) {
      return "unknown";
    }

    OSVERSIONINFOEXW version {};
    version.dwOSVersionInfoSize = sizeof(version);
    if (rtl_get_version(&version) < 0) {
      return "unknown";
    }

    const bool is_workstation = version.wProductType == VER_NT_WORKSTATION;
    DWORD product_type = 0;
    GetProductInfo(version.dwMajorVersion, version.dwMinorVersion, 0, 0, &product_type);
    const auto edition = windows_edition_name(product_type, is_workstation);

    std::ostringstream result;
    if (is_workstation) {
      result << (version.dwBuildNumber >= 22000 ? "Windows 11" : "Windows 10");
    }
    else {
      result << "Windows Server";
    }
    if (!edition.empty()) {
      result << ' ' << edition;
    }
    result << ' ' << version.dwMajorVersion << '.'
           << version.dwMinorVersion << '.'
           << version.dwBuildNumber;
    return result.str();
  }

  // Note: This does NOT append a null terminator
  void
  append_string_to_environment_block(wchar_t *env_block, int &offset, const std::wstring &wstr) {
    std::memcpy(&env_block[offset], wstr.data(), wstr.length() * sizeof(wchar_t));
    offset += wstr.length();
  }

  std::wstring
  create_environment_block(bp::environment &env) {
    int size = 0;
    for (const auto &entry : env) {
      auto name = entry.get_name();
      auto value = entry.to_string();
      size += from_utf8(name).length() + 1 /* L'=' */ + from_utf8(value).length() + 1 /* L'\0' */;
    }

    size += 1 /* L'\0' */;

    std::vector<wchar_t> env_block(size);
    int offset = 0;
    for (const auto &entry : env) {
      auto name = entry.get_name();
      auto value = entry.to_string();

      // Construct the NAME=VAL\0 string
      append_string_to_environment_block(env_block.data(), offset, from_utf8(name));
      env_block[offset++] = L'=';
      append_string_to_environment_block(env_block.data(), offset, from_utf8(value));
      env_block[offset++] = L'\0';
    }

    // Append a final null terminator
    env_block[offset++] = L'\0';

    return std::wstring(env_block.data(), offset);
  }

  LPPROC_THREAD_ATTRIBUTE_LIST
  allocate_proc_thread_attr_list(DWORD attribute_count) {
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(NULL, attribute_count, 0, &size);
    if (size == 0) return nullptr;

    auto list = (LPPROC_THREAD_ATTRIBUTE_LIST) HeapAlloc(GetProcessHeap(), 0, size);
    if (list == NULL) {
      return NULL;
    }

    if (!InitializeProcThreadAttributeList(list, attribute_count, 0, &size)) {
      HeapFree(GetProcessHeap(), 0, list);
      return NULL;
    }

    return list;
  }

  void
  free_proc_thread_attr_list(LPPROC_THREAD_ATTRIBUTE_LIST list) {
    DeleteProcThreadAttributeList(list);
    HeapFree(GetProcessHeap(), 0, list);
  }

  /**
   * @brief Create a `bp::child` object from the results of launching a process.
   * @param process_launched A boolean indicating if the launch was successful.
   * @param cmd The command that was used to launch the process.
   * @param ec A reference to an `std::error_code` object that will store any error that occurred during the launch.
   * @param process_info A reference to a `PROCESS_INFORMATION` structure that contains information about the new process.
   * @return A `bp::child` object representing the new process, or an empty `bp::child` object if the launch failed.
   */
  bp::child
  create_boost_child_from_results(bool process_launched, const std::string &cmd, std::error_code &ec, PROCESS_INFORMATION &process_info) {
    // Use RAII to ensure the process is closed when we're done with it, even if there was an error.
    auto close_process_handles = util::fail_guard([process_launched, process_info]() {
      if (process_launched) {
        CloseHandle(process_info.hThread);
        CloseHandle(process_info.hProcess);
      }
    });

    if (ec) {
      // If there was an error, return an empty bp::child object
      return bp::child();
    }

    if (process_launched) {
      // If the launch was successful, create a new bp::child object representing the new process
      auto child = bp::child((bp::pid_t) process_info.dwProcessId);
      BOOST_LOG(info) << cmd << " running with PID "sv << child.id();
      return child;
    }
    else {
      auto winerror = GetLastError();
      BOOST_LOG(error) << "Failed to launch process: "sv << winerror;
      ec = std::make_error_code(std::errc::invalid_argument);
      // We must NOT attach the failed process here, since this case can potentially be induced by ACL
      // manipulation (denying yourself execute permission) to cause an escalation of privilege.
      // So to protect ourselves against that, we'll return an empty child process instead.
      return bp::child();
    }
  }

  /**
   * @brief Impersonate the current user and invoke the callback function.
   * @param user_token A handle to the user's token that was obtained from the shell.
   * @param callback A function that will be executed while impersonating the user.
   * @return Object that will store any error that occurred during the impersonation
   */
  std::error_code
  impersonate_current_user(HANDLE user_token, std::function<void()> callback) {
    std::error_code ec;
    // Impersonate the user when launching the process. This will ensure that appropriate access
    // checks are done against the user token, not our SYSTEM token. It will also allow network
    // shares and mapped network drives to be used as launch targets, since those credentials
    // are stored per-user.
    if (!ImpersonateLoggedOnUser(user_token)) {
      auto winerror = GetLastError();
      // Log the failure of impersonating the user and its error code
      BOOST_LOG(error) << "Failed to impersonate user: "sv << winerror;
      ec = std::make_error_code(std::errc::permission_denied);
      return ec;
    }

    // Execute the callback function while impersonating the user
    callback();

    // End impersonation of the logged on user. If this fails (which is extremely unlikely),
    // we will be running with an unknown user token. The only safe thing to do in that case
    // is terminate ourselves.
    if (!RevertToSelf()) {
      auto winerror = GetLastError();
      // Log the failure of reverting to self and its error code
      BOOST_LOG(fatal) << "Failed to revert to self after impersonation: "sv << winerror;
      DebugBreak();
    }

    return ec;
  }

  /**
   * @brief Create a `STARTUPINFOEXW` structure for launching a process.
   * @param startup_info The caller owns this storage for the lifetime of the attribute list.
   * @param file A pointer to a `FILE` object that will be used as the standard output and error for the new process, or null if not needed.
   * @param job A job object handle to insert the new process into. This pointer must remain valid for the life of this startup info.
   * @param ec A reference to a `std::error_code` object that will store any error that occurred during the creation of the structure.
   */
  void
  create_startup_info(STARTUPINFOEXW &startup_info, FILE *file, HANDLE *job, std::error_code &ec, std::size_t job_count = 1) {
    startup_info.StartupInfo.cb = sizeof(startup_info);

    // Allocate a process attribute list with space for 2 elements
    startup_info.lpAttributeList = allocate_proc_thread_attr_list(2);
    if (startup_info.lpAttributeList == NULL) {
      // If the allocation failed, set ec to an appropriate error code and return the structure
      ec = std::make_error_code(std::errc::not_enough_memory);
      return;
    }

    if (file) {
      // If a file was provided, get its handle and use it as the standard output and error for the new process
      HANDLE log_file_handle = (HANDLE) _get_osfhandle(_fileno(file));

      // Populate std handles if the caller gave us a log file to use
      startup_info.StartupInfo.dwFlags |= STARTF_USESTDHANDLES;
      startup_info.StartupInfo.hStdInput = NULL;
      startup_info.StartupInfo.hStdOutput = log_file_handle;
      startup_info.StartupInfo.hStdError = log_file_handle;

      // Allow the log file handle to be inherited by the child process (without inheriting all of
      // our inheritable handles, such as our own log file handle created by SunshineSvc).
      //
      // Note: The value we point to here must be valid for the lifetime of the attribute list,
      // so we need to point into the STARTUPINFO instead of our log_file_variable on the stack.
      if (!UpdateProcThreadAttribute(startup_info.lpAttributeList,
            0,
            PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            &startup_info.StartupInfo.hStdOutput,
            sizeof(startup_info.StartupInfo.hStdOutput),
            nullptr,
            nullptr)) {
        ec = {static_cast<int>(GetLastError()), std::system_category()};
        return;
      }
    }

    if (job) {
      // Atomically insert the new process into the specified job.
      //
      // Note: The value we point to here must be valid for the lifetime of the attribute list,
      // so we take a HANDLE* instead of just a HANDLE to use the caller's stack storage.
      if (!UpdateProcThreadAttribute(startup_info.lpAttributeList,
            0,
            PROC_THREAD_ATTRIBUTE_JOB_LIST,
            job,
            sizeof(*job) * job_count,
            nullptr,
            nullptr)) {
        ec = {static_cast<int>(GetLastError()), std::system_category()};
      }
    }
  }

  bool
  initialize_user_registry() {
    // Keep HKCR caching enabled: Shell association queries temporarily override
    // that merged view. Disabling a key's cache also prevents overriding it.
    static const bool initialized = RegDisablePredefinedCache() == ERROR_SUCCESS;
    return initialized;
  }

  std::mutex &
  user_registry_mutex() {
    static std::mutex mutex;
    return mutex;
  }

  /**
   * @brief Override the merged classes view for a Shell association query.
   * @param token The primary token identifying the user to use, or `NULL` to restore the original view.
   * @return `true` if the override or restore operation was successful.
   */
  bool
  override_user_classes_root(HANDLE token) {
    HKEY user_classes_root = NULL;
    if (token) {
      auto err = RegOpenUserClassesRoot(token, 0, KEY_READ, &user_classes_root);
      if (err != ERROR_SUCCESS) {
        BOOST_LOG(error) << "Failed to open classes root for target user: "sv << err;
        return false;
      }
    }
    auto close_classes_root = util::fail_guard([user_classes_root]() {
      if (user_classes_root) {
        RegCloseKey(user_classes_root);
      }
    });

    auto err = RegOverridePredefKey(HKEY_CLASSES_ROOT, user_classes_root);
    if (err != ERROR_SUCCESS) {
      BOOST_LOG(error) << "Failed to override HKEY_CLASSES_ROOT: "sv << err;
      return false;
    }

    return true;
  }

  /**
   * @brief Quote/escape an argument according to the Windows parsing convention.
   * @param argument The raw argument to process.
   * @return An argument string suitable for use by CreateProcess().
   */
  std::wstring
  escape_argument(const std::wstring &argument) {
    // If there are no characters requiring quoting/escaping, we're done
    if (argument.find_first_of(L" \t\n\v\"") == argument.npos) {
      return argument;
    }

    // The algorithm implemented here comes from a MSDN blog post:
    // https://web.archive.org/web/20120201194949/http://blogs.msdn.com/b/twistylittlepassagesallalike/archive/2011/04/23/everyone-quotes-arguments-the-wrong-way.aspx
    std::wstring escaped_arg;
    escaped_arg.push_back(L'"');
    for (auto it = argument.begin();; it++) {
      auto backslash_count = 0U;
      while (it != argument.end() && *it == L'\\') {
        it++;
        backslash_count++;
      }

      if (it == argument.end()) {
        escaped_arg.append(backslash_count * 2, L'\\');
        break;
      }
      else if (*it == L'"') {
        escaped_arg.append(backslash_count * 2 + 1, L'\\');
      }
      else {
        escaped_arg.append(backslash_count, L'\\');
      }

      escaped_arg.push_back(*it);
    }
    escaped_arg.push_back(L'"');
    return escaped_arg;
  }

  /**
   * @brief Expand environment variables in a command string using the provided environment.
   * @details This function manually expands %VAR% syntax using variables from the given
   *          boost::environment, which may contain Sunshine-specific variables like
   *          SUNSHINE_CLIENT_WIDTH that are not in the current process environment.
   * @param cmd The command string potentially containing %VAR% syntax.
   * @param env The environment to use for variable lookup.
   * @return The command string with environment variables expanded.
   */
  std::string
  expand_env_vars_in_cmd(const std::string &cmd, const bp::environment &env) {
    // Quick check: if no '%' character, return as-is
    if (cmd.find('%') == std::string::npos) {
      return cmd;
    }

    std::string result;
    result.reserve(cmd.size() * 2);  // Reserve extra space for potential expansion

    size_t i = 0;
    while (i < cmd.size()) {
      if (cmd[i] == '%') {
        // Look for the closing '%'
        size_t end = cmd.find('%', i + 1);
        if (end != std::string::npos && end > i + 1) {
          // Extract the variable name
          std::string var_name = cmd.substr(i + 1, end - i - 1);

          // Handle %% escape (becomes single %)
          if (var_name.empty()) {
            result += '%';
            i = end + 1;
            continue;
          }

          // Look up the variable in the provided environment (case-insensitive)
          bool found = false;
          for (const auto &entry : env) {
            if (boost::iequals(entry.get_name(), var_name)) {
              result += entry.to_string();
              found = true;
              break;
            }
          }

          if (found) {
            i = end + 1;
            continue;
          }

          // If not found in provided env, try the current process environment.
          // The command text is UTF-8, so the variable name and its value go
          // through the wide API; the ANSI value was in the system code page.
          const std::wstring wide_name = from_utf8(var_name);
          std::wstring sys_val_buf(32768, L'\0');
          DWORD sys_len = wide_name.empty() ? 0 : GetEnvironmentVariableW(wide_name.c_str(), sys_val_buf.data(), static_cast<DWORD>(sys_val_buf.size()));
          if (sys_len > 0 && sys_len < sys_val_buf.size()) {
            result += to_utf8(std::wstring(sys_val_buf.data(), sys_len));
            i = end + 1;
            continue;
          }

          // Variable not found, keep the original %VAR% syntax
          result += cmd.substr(i, end - i + 1);
          i = end + 1;
        }
        else {
          // No closing '%', keep the character as-is
          result += cmd[i];
          i++;
        }
      }
      else {
        result += cmd[i];
        i++;
      }
    }

    if (result != cmd) {
      BOOST_LOG(debug) << "Expanded command: "sv << cmd << " -> "sv << result;
    }

    return result;
  }

  /**
   * @brief Escape an argument according to cmd's parsing convention.
   * @param argument An argument already escaped by `escape_argument()`.
   * @return An argument string suitable for use by cmd.exe.
   */
  std::wstring
  escape_argument_for_cmd(const std::wstring &argument) {
    // Start with the original string and modify from there
    std::wstring escaped_arg = argument;

    // Look for the next cmd metacharacter
    size_t match_pos = 0;
    while ((match_pos = escaped_arg.find_first_of(L"()%!^\"<>&|", match_pos)) != std::wstring::npos) {
      // Insert an escape character and skip past the match
      escaped_arg.insert(match_pos, 1, L'^');
      match_pos += 2;
    }

    return escaped_arg;
  }

  /**
   * @brief Resolve the given raw command into a proper command string for CreateProcess().
   * @details This converts URLs and non-executable file paths into a runnable command like ShellExecute().
   * @param raw_cmd The raw command provided by the user.
   * @param working_dir The working directory for the new process.
   * @param token The user token currently being impersonated or `NULL` if running as ourselves.
   * @param creation_flags The creation flags for CreateProcess(), which may be modified by this function.
   * @return A command string suitable for use by CreateProcess().
   */
  std::wstring
  resolve_command_string(const std::string &raw_cmd, const std::wstring &working_dir, HANDLE token, DWORD &creation_flags) {
    std::wstring raw_cmd_w = from_utf8(raw_cmd);

    // First, convert the given command into parts so we can get the executable/file/URL without parameters
    auto raw_cmd_parts = boost::program_options::split_winmain(raw_cmd_w);
    if (raw_cmd_parts.empty()) {
      // This is highly unexpected, but we'll just return the raw string and hope for the best.
      BOOST_LOG(warning) << "Failed to split command string: "sv << raw_cmd;
      return from_utf8(raw_cmd);
    }

    auto raw_target = raw_cmd_parts.at(0);
    std::wstring lookup_string;
    HRESULT res;

    if (PathIsURLW(raw_target.c_str())) {
      std::array<WCHAR, 128> scheme;

      DWORD out_len = scheme.size();
      res = UrlGetPartW(raw_target.c_str(), scheme.data(), &out_len, URL_PART_SCHEME, 0);
      if (res != S_OK) {
        BOOST_LOG(warning) << "Failed to extract URL scheme from URL: "sv << raw_target << " ["sv << util::hex(res).to_string_view() << ']';
        return from_utf8(raw_cmd);
      }

      // If the target is a URL, the class is found using the URL scheme (prior to and not including the ':')
      lookup_string = scheme.data();
    }
    else {
      // If the target is not a URL, assume it's a regular file path
      auto extension = PathFindExtensionW(raw_target.c_str());
      if (extension == nullptr || *extension == 0) {
        // If the file has no extension, assume it's a command and allow CreateProcess()
        // to try to find it via PATH
        return from_utf8(raw_cmd);
      }
      else if (boost::iequals(extension, L".exe")) {
        // If the file has an .exe extension, we will bypass the resolution here and
        // directly pass the unmodified command string to CreateProcess(). The argument
        // escaping rules are subtly different between CreateProcess() and ShellExecute(),
        // and we want to preserve backwards compatibility with older configs.
        return from_utf8(raw_cmd);
      }

      // For regular files, the class is found using the file extension (including the dot)
      lookup_string = extension;
    }

    std::array<WCHAR, MAX_PATH> shell_command_string;
    bool needs_cmd_escaping = false;
    {
      // Overriding HKCR affects process-wide state, so serialize all calls
      // to ensure the handle state is consistent while we perform the command query.
      auto lg = std::lock_guard(user_registry_mutex());

      if (!initialize_user_registry() || !override_user_classes_root(token)) {
        return from_utf8(raw_cmd);
      }
      auto restore_classes_root = util::fail_guard([]() {
        override_user_classes_root(NULL);
      });

      // HKCU follows the impersonated user because its cache is disabled. HKCR
      // keeps the explicit merged user/system view established above.
      DWORD out_len = shell_command_string.size();
      // run_command already impersonates token; nesting would revert its caller.
      res = AssocQueryStringW(ASSOCF_NOTRUNCATE, ASSOCSTR_COMMAND, lookup_string.c_str(), L"open", shell_command_string.data(), &out_len);

      // In some cases (UWP apps), we might not have a command for this target. If that happens,
      // we'll have to launch via cmd.exe. This prevents proper job tracking, but that was already
      // broken for UWP apps anyway due to how they are started by Windows. Even 'start /wait'
      // doesn't work properly for UWP, so really no termination tracking seems to work at all.
      //
      // FIXME: Maybe we can improve this in the future.
      if (res == HRESULT_FROM_WIN32(ERROR_NO_ASSOCIATION)) {
        BOOST_LOG(warning) << "Using trampoline to handle target: "sv << raw_cmd;
        std::wcscpy(shell_command_string.data(), L"cmd.exe /c start \"\" /wait \"%1\" %*");
        needs_cmd_escaping = true;

        // We must suppress the console window that would otherwise appear when starting cmd.exe.
        creation_flags &= ~CREATE_NEW_CONSOLE;
        creation_flags |= CREATE_NO_WINDOW;

        res = S_OK;
      }
    }

    if (res != S_OK) {
      BOOST_LOG(warning) << "Failed to query command string for raw command: "sv << raw_cmd << " ["sv << util::hex(res).to_string_view() << ']';
      return from_utf8(raw_cmd);
    }

    // Finally, construct the real command string that will be passed into CreateProcess().
    // We support common substitutions (%*, %1, %2, %L, %W, %V, etc), but there are other
    // uncommon ones that are unsupported here.
    //
    // https://web.archive.org/web/20111002101214/http://msdn.microsoft.com/en-us/library/windows/desktop/cc144101(v=vs.85).aspx
    std::wstring cmd_string { shell_command_string.data() };
    size_t match_pos = 0;
    while ((match_pos = cmd_string.find_first_of(L'%', match_pos)) != std::wstring::npos) {
      std::wstring match_replacement;

      // If no additional character exists after the match, the dangling '%' is stripped
      if (match_pos + 1 == cmd_string.size()) {
        cmd_string.erase(match_pos, 1);
        break;
      }

      // Shell command replacements are strictly '%' followed by a single non-'%' character
      auto next_char = std::tolower(cmd_string.at(match_pos + 1));
      switch (next_char) {
        // Escape character
        case L'%':
          match_replacement = L'%';
          break;

        // Argument replacements
        case L'0':
        case L'1':
        case L'2':
        case L'3':
        case L'4':
        case L'5':
        case L'6':
        case L'7':
        case L'8':
        case L'9': {
          // Arguments numbers are 1-based, except for %0 which is equivalent to %1
          int index = next_char - L'0';
          if (next_char != L'0') {
            index--;
          }

          // Replace with the matching argument, or nothing if the index is invalid
          if (index < raw_cmd_parts.size()) {
            match_replacement = raw_cmd_parts.at(index);
          }
          break;
        }

        // All arguments following the target
        case L'*':
          for (int i = 1; i < raw_cmd_parts.size(); i++) {
            // Insert a space before arguments after the first one
            if (i > 1) {
              match_replacement += L' ';
            }

            // Argument escaping applies only to %*, not the single substitutions like %2
            auto escaped_argument = escape_argument(raw_cmd_parts.at(i));
            if (needs_cmd_escaping) {
              // If we're using the cmd.exe trampoline, we'll need to add additional escaping
              escaped_argument = escape_argument_for_cmd(escaped_argument);
            }
            match_replacement += escaped_argument;
          }
          break;

        // Long file path of target
        case L'l':
        case L'd':
        case L'v': {
          std::array<WCHAR, MAX_PATH> path;
          std::array<PCWCHAR, 2> other_dirs { working_dir.c_str(), nullptr };

          // PathFindOnPath() is a little gross because it uses the same
          // buffer for input and output, so we need to copy our input
          // into the path array.
          std::wcsncpy(path.data(), raw_target.c_str(), path.size());
          if (path[path.size() - 1] != 0) {
            // The path was so long it was truncated by this copy. We'll
            // assume it was an absolute path (likely) and use it unmodified.
            match_replacement = raw_target;
          }
          // See if we can find the path on our search path or working directory
          else if (PathFindOnPathW(path.data(), other_dirs.data())) {
            match_replacement = std::wstring { path.data() };
          }
          else {
            // We couldn't find the target, so we'll just hope for the best
            match_replacement = raw_target;
          }
          break;
        }

        // Working directory
        case L'w':
          match_replacement = working_dir;
          break;

        default:
          BOOST_LOG(warning) << "Unsupported argument replacement: %%" << next_char;
          break;
      }

      // Replace the % and following character with the match replacement
      cmd_string.replace(match_pos, 2, match_replacement);

      // Skip beyond the match replacement itself to prevent recursive replacement
      match_pos += match_replacement.size();
    }

    BOOST_LOG(info) << "Resolved user-provided command '"sv << raw_cmd << "' to '"sv << cmd_string << '\'';
    return cmd_string;
  }

  // Validate the primary token used by the verified runtime. A failure to
  // identify the account must not fall back to launching as LocalSystem.
  static bool
  token_is_non_system_administrator(HANDLE token) {
    alignas(TOKEN_USER) BYTE buffer[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD size = 0;
    if (!GetTokenInformation(token, TokenUser, buffer, sizeof(buffer), &size) ||
        IsWellKnownSid(reinterpret_cast<const TOKEN_USER *>(buffer)->User.Sid, WinLocalSystemSid)) {
      return false;
    }

    // A limited administrator token has the group deny-only.
    HANDLE impersonation_token = nullptr;
    if (!DuplicateToken(token, SecurityIdentification, &impersonation_token)) return false;
    const auto close = util::fail_guard([&]() { CloseHandle(impersonation_token); });
    return IsUserAdmin(impersonation_token);
  }

  static bp::child
  launch_command(bool elevated, bool interactive, const std::string &cmd, boost::filesystem::path &working_dir,
                 const bp::environment &env, FILE *file, std::error_code &ec, HANDLE job,
                 const std::filesystem::path &application, elevated_command_token_e token_source, HANDLE parent_job = nullptr,
                 PROCESS_INFORMATION *suspended = nullptr);

  /**
   * @brief Run a command on the users profile.
   *
   * Launches a child process as the user, using the current user's environment and a specific working directory.
   *
   * @param elevated Specify whether to elevate the process.
   * @param interactive Specify whether this will run in a window or hidden.
   * @param cmd The command to run.
   * @param working_dir The working directory for the new process.
   * @param env The environment variables to use for the new process.
   * @param file A file object to redirect the child process's output to (may be `nullptr`).
   * @param ec An error code, set to indicate any errors that occur during the launch process.
   * @param group A pointer to a `bp::group` object to which the new process should belong (may be `nullptr`).
   * @return A `bp::child` object representing the new process, or an empty `bp::child` object if the launch fails.
   */
  bp::child
  run_command(bool elevated, bool interactive, const std::string &cmd, boost::filesystem::path &working_dir, const bp::environment &env, FILE *file, std::error_code &ec, bp::group *group) {
    const HANDLE job = group ? group->native_handle() : nullptr;
    if (group && (!job || job == INVALID_HANDLE_VALUE)) {
      ec = std::make_error_code(std::errc::invalid_argument);
      return {};
    }
    return launch_command(elevated, interactive, cmd, working_dir, env, file, ec, job, {}, elevated_command_token_e::user_session);
  }

  suspended_job_process_t
  create_suspended_elevated_process_in_job(const std::filesystem::path &application, const std::string &cmd,
                                          boost::filesystem::path &working_dir, const bp::environment &env,
                                          std::error_code &ec, HANDLE job, elevated_command_token_e token_source, HANDLE parent_job) {
    if (!application.is_absolute() || !job || job == INVALID_HANDLE_VALUE ||
        (token_source == elevated_command_token_e::system_session && !parent_job)) {
      ec = std::make_error_code(std::errc::invalid_argument);
      return {};
    }
    PROCESS_INFORMATION info {};
    launch_command(true, false, cmd, working_dir, env, nullptr, ec, job, application, token_source, parent_job, &info);
    return {info.hProcess, info.hThread};
  }

  static bp::child
  launch_command(bool elevated, bool interactive, const std::string &cmd, boost::filesystem::path &working_dir,
                 const bp::environment &env, FILE *file, std::error_code &ec, HANDLE job,
                 const std::filesystem::path &application, elevated_command_token_e token_source, HANDLE parent_job,
                 PROCESS_INFORMATION *suspended) {
    const bool exact = !application.empty();
    const auto *application_name = exact ? application.c_str() : nullptr;
    std::wstring start_dir = working_dir.wstring();

    // Validate lpCurrentDirectory before CreateProcessW for an actionable log entry.
    if (!start_dir.empty()) {
      // Keep drive roots such as "C:\" intact.
      std::wstring probe_dir = start_dir;
      while (probe_dir.size() > 1 && (probe_dir.back() == L'\\' || probe_dir.back() == L'/') && probe_dir[probe_dir.size() - 2] != L':') {
        probe_dir.pop_back();
      }

      const auto probe_attributes = GetFileAttributesW(probe_dir.c_str());
      if (probe_attributes == INVALID_FILE_ATTRIBUTES ||
          (probe_attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        const auto probe_error = probe_attributes == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_DIRECTORY;
        BOOST_LOG(warning) << "Working directory ["sv << to_utf8(start_dir) << "] does not exist or is not accessible (error "
                           << util::hex(probe_error).to_string_view() << ")."sv;
      }
    }

    STARTUPINFOEXW startup_info {};
    HANDLE jobs[] {parent_job ? parent_job : job, job};
    create_startup_info(startup_info, file, job ? jobs : nullptr, ec, parent_job ? 2 : 1);
    auto attr_list_free = util::fail_guard([list = startup_info.lpAttributeList]() {
      if (list) free_proc_thread_attr_list(list);
    });
    if (ec) return {};
    PROCESS_INFORMATION process_info {};

    // Clone the environment to create a local copy. Boost.Process (bp) shares the environment with all spawned processes.
    // Since we're going to modify the 'env' variable by merging user-specific environment variables into it,
    // we make a clone to prevent side effects to the shared environment.
    bp::environment cloned_env = env;

    DWORD creation_flags = EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT | CREATE_BREAKAWAY_FROM_JOB;
    if (suspended) creation_flags |= CREATE_SUSPENDED;

    // Create a new console for interactive processes and use no console for non-interactive processes
    creation_flags |= interactive ? CREATE_NEW_CONSOLE : CREATE_NO_WINDOW;

    // Find the PATH variable in our environment block using a case-insensitive search
    auto sunshine_wenv = boost::this_process::wenvironment();
    std::wstring path_var_name { L"PATH" };
    std::wstring old_path_val;
    auto itr = std::find_if(sunshine_wenv.cbegin(), sunshine_wenv.cend(), [&](const auto &e) { return boost::iequals(e.get_name(), path_var_name); });
    if (itr != sunshine_wenv.cend()) {
      // Use the existing variable if it exists, since Boost treats these as case-sensitive.
      path_var_name = itr->get_name();
      old_path_val = sunshine_wenv[path_var_name].to_string();
    }

    // Temporarily prepend the specified working directory to PATH to ensure CreateProcess()
    // will (preferentially) find binaries that reside in the working directory.
    if (!exact) sunshine_wenv[path_var_name].assign(start_dir + L";" + old_path_val);

    // Restore the old PATH value for our process when we're done here
    auto restore_path = util::fail_guard([&]() {
      if (exact) return;
      if (old_path_val.empty()) {
        sunshine_wenv[path_var_name].clear();
      }
      else {
        sunshine_wenv[path_var_name].assign(old_path_val);
      }
    });

    BOOL ret = FALSE;
    DWORD launch_error = ERROR_SUCCESS;
    if (token_source == elevated_command_token_e::system_session) {
      using remote_connect::windows_service_job::handle_t;
      using remote_connect::windows_service_job::process_environment_name;
      std::array<wchar_t, 16> pid_text {};
      const auto length = GetEnvironmentVariableW(process_environment_name, pid_text.data(), static_cast<DWORD>(pid_text.size()));
      if (!is_running_as_system() || !length || length >= pid_text.size()) {
        ec = std::make_error_code(std::errc::permission_denied);
        return {};
      }
      wchar_t *end = nullptr;
      const auto pid = std::wcstoul(pid_text.data(), &end, 10);
      DWORD session = 0;
      if (!pid || *end || !ProcessIdToSessionId(pid, &session) || session != 0) {
        ec = std::make_error_code(std::errc::permission_denied);
        return {};
      }

      const auto report_error = [&ec](std::string_view operation) {
        ec = {static_cast<int>(GetLastError()), std::system_category()};
        if (!ec) ec = std::make_error_code(std::errc::permission_denied);
        BOOST_LOG(warning) << operation << " for the background process: " << ec.value();
      };
      handle_t service(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid), CloseHandle);
      HANDLE current = nullptr;
      HANDLE token = nullptr;
      alignas(TOKEN_USER) std::array<std::byte, sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE> user {};
      DWORD user_size = 0;
      if (!service || !OpenProcessToken(service.get(), TOKEN_QUERY | TOKEN_DUPLICATE, &current)) {
        report_error("Opening the service token");
      } else if (!GetTokenInformation(current, TokenUser, user.data(), static_cast<DWORD>(user.size()), &user_size) ||
                 !IsWellKnownSid(reinterpret_cast<const TOKEN_USER *>(user.data())->User.Sid, WinLocalSystemSid)) {
        ec = std::make_error_code(std::errc::permission_denied);
      } else if (!DuplicateTokenEx(current, TOKEN_ASSIGN_PRIMARY | TOKEN_DUPLICATE | TOKEN_QUERY,
                                   nullptr, SecurityImpersonation, TokenPrimary, &token)) {
        report_error("DuplicateTokenEx");
      } else {
        auto env_block = create_environment_block(cloned_env);
        auto wcmd = from_utf8(cmd);
        ret = CreateProcessAsUserW(token, application_name, wcmd.data(), nullptr, nullptr, FALSE, creation_flags,
                                   env_block.data(), start_dir.c_str(), &startup_info.StartupInfo, &process_info);
        if (!ret) report_error("CreateProcessAsUserW");
      }
      if (token) CloseHandle(token);
      if (current) CloseHandle(current);
      if (ec) return {};
    } else if (token_source == elevated_command_token_e::user_session && is_running_as_system()) {
      // Duplicate the current user's token
      HANDLE user_token = retrieve_users_token(elevated);
      if (!user_token) {
        // Fail the launch rather than risking launching with Sunshine's permissions unmodified.
        ec = std::make_error_code(std::errc::permission_denied);
        return bp::child();
      }

      // Use RAII to ensure the shell token is closed when we're done with it
      auto token_close = util::fail_guard([user_token]() {
        CloseHandle(user_token);
      });

      if (exact && !token_is_non_system_administrator(user_token)) {
        ec = std::make_error_code(std::errc::permission_denied);
        return {};
      }

      // Populate env with user-specific environment variables
      if (!exact && !merge_user_environment_block(cloned_env, user_token)) {
        ec = std::make_error_code(std::errc::not_enough_memory);
        return bp::child();
      }

      // Open the process as the current user account, elevation is handled in the token itself.
      ec = impersonate_current_user(user_token, [&]() {
        std::wstring env_block = create_environment_block(cloned_env);
        // Expand environment variables in the command using cloned_env (which contains SUNSHINE_* vars)
        std::wstring wcmd = exact ? from_utf8(cmd) :
                                    resolve_command_string(expand_env_vars_in_cmd(cmd, cloned_env), start_dir, user_token, creation_flags);
        ret = CreateProcessAsUserW(user_token,
          application_name,
          wcmd.data(),
          NULL,
          NULL,
          !!(startup_info.StartupInfo.dwFlags & STARTF_USESTDHANDLES),
          creation_flags,
          env_block.data(),
          start_dir.empty() ? NULL : start_dir.c_str(),
          (LPSTARTUPINFOW) &startup_info,
          &process_info);
        if (!ret) launch_error = GetLastError();
      });
    }
    // Otherwise, launch the process using CreateProcessW()
    // This will inherit the elevation of whatever the user launched Sunshine with.
    else {
      // Open our current token to resolve environment variables
      HANDLE process_token;
      if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &process_token)) {
        ec = std::make_error_code(std::errc::permission_denied);
        return bp::child();
      }
      auto token_close = util::fail_guard([process_token]() {
        CloseHandle(process_token);
      });

      if (exact && !token_is_non_system_administrator(process_token)) {
        ec = std::make_error_code(std::errc::permission_denied);
        return {};
      }

      // Populate env with user-specific environment variables
      if (!exact && !merge_user_environment_block(cloned_env, process_token)) {
        ec = std::make_error_code(std::errc::not_enough_memory);
        return bp::child();
      }

      std::wstring env_block = create_environment_block(cloned_env);
      // Expand environment variables in the command using cloned_env (which contains SUNSHINE_* vars)
      std::wstring wcmd = exact ? from_utf8(cmd) :
                                  resolve_command_string(expand_env_vars_in_cmd(cmd, cloned_env), start_dir, NULL, creation_flags);
      ret = CreateProcessW(application_name,
        wcmd.data(),
        NULL,
        NULL,
        !!(startup_info.StartupInfo.dwFlags & STARTF_USESTDHANDLES),
        creation_flags,
        env_block.data(),
        start_dir.empty() ? NULL : start_dir.c_str(),
        (LPSTARTUPINFOW) &startup_info,
        &process_info);
      if (!ret) launch_error = GetLastError();
    }

    if (ret && suspended) {
      *suspended = process_info;
      return {};
    }
    if (!ret && launch_error != ERROR_SUCCESS) SetLastError(launch_error);
    // Use the results of the launch to create a bp::child object
    return create_boost_child_from_results(ret, cmd, ec, process_info);
  }

  HANDLE
  launch_gui_agent_process(std::error_code &ec) {
    ec.clear();
    std::wstring executable(32768, L'\0');
    const auto executable_length = GetModuleFileNameW(
      nullptr,
      executable.data(),
      static_cast<DWORD>(executable.size()));
    if (executable_length == 0) {
      ec = { static_cast<int>(GetLastError()), std::system_category() };
      return nullptr;
    }
    if (executable_length >= executable.size()) {
      ec = { ERROR_INSUFFICIENT_BUFFER, std::system_category() };
      return nullptr;
    }
    executable.resize(executable_length);

    const boost::filesystem::path sunshine_path { executable };
    const auto gui_dir = sunshine_path.parent_path() / L"assets" / L"gui";
    const auto gui_path = gui_dir / L"sunshine-gui.exe";
    const auto attributes = GetFileAttributesW(gui_path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
      ec = { static_cast<int>(GetLastError()), std::system_category() };
      return nullptr;
    }
    if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
      ec = std::make_error_code(std::errc::no_such_file_or_directory);
      return nullptr;
    }

    auto environment = boost::this_process::environment();
    auto working_dir = gui_dir;
    const auto command = "\"" + to_utf8(gui_path.wstring()) + "\" --hidden";
    auto child = run_command(false, false, command, working_dir, environment, nullptr, ec, nullptr);
    if (ec) {
      return nullptr;
    }
    const auto process_id = static_cast<DWORD>(child.id());
    HANDLE handle = nullptr;
    if (process_id != 0) {
      handle = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id);
    }
    child.detach();
    if (handle == nullptr) {
      const auto error = GetLastError();
      ec = { static_cast<int>(error == ERROR_SUCCESS ? ERROR_INVALID_HANDLE : error), std::system_category() };
      return nullptr;
    }
    return handle;
  }

  std::error_code
  launch_gui_agent() {
    std::error_code ec;
    const auto handle = launch_gui_agent_process(ec);
    if (handle != nullptr) {
      CloseHandle(handle);
    }
    return ec;
  }

  /**
   * @brief Open a url in the default web browser.
   * @param url The url to open.
   */
  void
  open_url(const std::string &url) {
    const std::string cmd_path = "assets/gui/sunshine-gui.exe";
    const std::string cmd_args = "--url=" + url;

    boost::process::v1::environment _env = boost::this_process::environment();
    auto working_dir = boost::filesystem::path();
    std::error_code ec;

    auto child = run_command(false, false, cmd_path + " " + cmd_args, working_dir, _env, nullptr, ec, nullptr);
    if (ec) {
      BOOST_LOG(warning) << "Couldn't open url ["sv << url << "]: System: "sv << ec.message();
    }
    else {
      BOOST_LOG(debug) << "Opened url ["sv << url << "]"sv;
      child.detach();
    }
  }

  /**
   * @brief Open a url directly in the system default browser.
   * @details Uses run_command to let the system handle URL opening directly.
   * @param url The url to open.
   */
  void
  open_url_in_browser(const std::string &url) {
    boost::process::v1::environment _env = boost::this_process::environment();
    auto working_dir = boost::filesystem::path();
    std::error_code ec;

    auto child = run_command(false, false, url, working_dir, _env, nullptr, ec, nullptr);
    if (ec) {
      BOOST_LOG(warning) << "Couldn't open url ["sv << url << "]: System: "sv << ec.message();
    }
    else {
      BOOST_LOG(info) << "Opened url ["sv << url << "]"sv;
      child.detach();
    }
  }

  void
  adjust_thread_priority(thread_priority_e priority) {
    int win32_priority;

    switch (priority) {
      case thread_priority_e::low:
        win32_priority = THREAD_PRIORITY_BELOW_NORMAL;
        break;
      case thread_priority_e::normal:
        win32_priority = THREAD_PRIORITY_NORMAL;
        break;
      case thread_priority_e::high:
        win32_priority = THREAD_PRIORITY_ABOVE_NORMAL;
        break;
      case thread_priority_e::critical:
        win32_priority = THREAD_PRIORITY_HIGHEST;
        break;
      default:
        BOOST_LOG(error) << "Unknown thread priority: "sv << (int) priority;
        return;
    }

    if (!SetThreadPriority(GetCurrentThread(), win32_priority)) {
      auto winerr = GetLastError();
      BOOST_LOG(warning) << "Unable to set thread priority to "sv << win32_priority << ": "sv << winerr;
    }
  }

  void
  streaming_will_start() {
    static std::once_flag load_wlanapi_once_flag;
    std::call_once(load_wlanapi_once_flag, []() {
      // wlanapi.dll is not installed by default on Windows Server, so we load it dynamically
      HMODULE wlanapi = LoadLibraryExA("wlanapi.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
      if (!wlanapi) {
        BOOST_LOG(debug) << "wlanapi.dll is not available on this OS"sv;
        return;
      }

      fn_WlanOpenHandle = (decltype(fn_WlanOpenHandle)) GetProcAddress(wlanapi, "WlanOpenHandle");
      fn_WlanCloseHandle = (decltype(fn_WlanCloseHandle)) GetProcAddress(wlanapi, "WlanCloseHandle");
      fn_WlanFreeMemory = (decltype(fn_WlanFreeMemory)) GetProcAddress(wlanapi, "WlanFreeMemory");
      fn_WlanEnumInterfaces = (decltype(fn_WlanEnumInterfaces)) GetProcAddress(wlanapi, "WlanEnumInterfaces");
      fn_WlanSetInterface = (decltype(fn_WlanSetInterface)) GetProcAddress(wlanapi, "WlanSetInterface");

      if (!fn_WlanOpenHandle || !fn_WlanCloseHandle || !fn_WlanFreeMemory || !fn_WlanEnumInterfaces || !fn_WlanSetInterface) {
        BOOST_LOG(error) << "wlanapi.dll is missing exports?"sv;

        fn_WlanOpenHandle = nullptr;
        fn_WlanCloseHandle = nullptr;
        fn_WlanFreeMemory = nullptr;
        fn_WlanEnumInterfaces = nullptr;
        fn_WlanSetInterface = nullptr;

        FreeLibrary(wlanapi);
        return;
      }
    });

    // Enable MMCSS scheduling for DWM
    DwmEnableMMCSS(true);

    // Reduce timer period to 0.5ms
    if (nt_set_timer_resolution_max()) {
      used_nt_set_timer_resolution = true;
    }
    else {
      BOOST_LOG(error) << "NtSetTimerResolution() failed, falling back to timeBeginPeriod()";
      timeBeginPeriod(1);
      used_nt_set_timer_resolution = false;
    }

    // Promote ourselves to high priority class
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);

    // Modify NVIDIA control panel settings again, in case they have been changed externally since sunshine launch
    nvprefs_instance.configure();

    // Enable low latency mode on all connected WLAN NICs if wlanapi.dll is available
    if (fn_WlanOpenHandle) {
      DWORD negotiated_version;

      if (fn_WlanOpenHandle(WLAN_API_MAKE_VERSION(2, 0), nullptr, &negotiated_version, &wlan_handle) == ERROR_SUCCESS) {
        PWLAN_INTERFACE_INFO_LIST wlan_interface_list;

        if (fn_WlanEnumInterfaces(wlan_handle, nullptr, &wlan_interface_list) == ERROR_SUCCESS) {
          for (DWORD i = 0; i < wlan_interface_list->dwNumberOfItems; i++) {
            if (wlan_interface_list->InterfaceInfo[i].isState == wlan_interface_state_connected) {
              // Enable media streaming mode for 802.11 wireless interfaces to reduce latency and
              // unnecessary background scanning operations that cause packet loss and jitter.
              //
              // https://docs.microsoft.com/en-us/windows-hardware/drivers/network/oid-wdi-set-connection-quality
              // https://docs.microsoft.com/en-us/previous-versions/windows/hardware/wireless/native-802-11-media-streaming
              BOOL value = TRUE;
              auto error = fn_WlanSetInterface(wlan_handle, &wlan_interface_list->InterfaceInfo[i].InterfaceGuid,
                wlan_intf_opcode_media_streaming_mode, sizeof(value), &value, nullptr);
              if (error == ERROR_SUCCESS) {
                BOOST_LOG(info) << "WLAN interface "sv << i << " is now in low latency mode"sv;
              }
            }
          }

          fn_WlanFreeMemory(wlan_interface_list);
        }
        else {
          fn_WlanCloseHandle(wlan_handle, nullptr);
          wlan_handle = NULL;
        }
      }
    }

    enable_mouse_keys();
  }

  void
  enable_mouse_keys() {
    // If there is no mouse connected, enable Mouse Keys to force the cursor to appear
    if (!GetSystemMetrics(SM_MOUSEPRESENT)) {
      // This function is invoked periodically (per encoded frame) so we must guard
      // against re-reading SPI_GETMOUSEKEYS after we've already enabled it; otherwise
      // the snapshot saved in previous_mouse_keys_state would be overwritten with
      // our own enabled state and streaming_will_stop() would fail to restore the
      // user's original Mouse Keys configuration.
      if (!enabled_mouse_keys) {
        BOOST_LOG(info) << "A mouse was not detected. Sunshine will enable Mouse Keys while streaming to force the mouse cursor to appear.";

        // Get the current state of Mouse Keys so we can restore it when streaming is over
        previous_mouse_keys_state.cbSize = sizeof(previous_mouse_keys_state);
        if (!SystemParametersInfoW(SPI_GETMOUSEKEYS, 0, &previous_mouse_keys_state, 0)) {
          auto winerr = GetLastError();
          BOOST_LOG(warning) << "Unable to get current state of Mouse Keys: "sv << winerr;
          return;
        }

        MOUSEKEYS new_mouse_keys_state = {};

        // Enable Mouse Keys
        new_mouse_keys_state.cbSize = sizeof(new_mouse_keys_state);
        new_mouse_keys_state.dwFlags = MKF_MOUSEKEYSON | MKF_AVAILABLE;
        new_mouse_keys_state.iMaxSpeed = 10;
        new_mouse_keys_state.iTimeToMaxSpeed = 1000;
        if (SystemParametersInfoW(SPI_SETMOUSEKEYS, 0, &new_mouse_keys_state, 0)) {
          // Remember to restore the previous settings when we stop streaming
          enabled_mouse_keys = true;
        }
        else {
          auto winerr = GetLastError();
          BOOST_LOG(warning) << "Unable to enable Mouse Keys: "sv << winerr;
        }
      }
    }
  }

  void
  streaming_will_stop() {
    // Demote ourselves back to normal priority class
    SetPriorityClass(GetCurrentProcess(), NORMAL_PRIORITY_CLASS);

    // End our 0.5ms timer request
    if (used_nt_set_timer_resolution) {
      used_nt_set_timer_resolution = false;
      if (!nt_set_timer_resolution_min()) {
        BOOST_LOG(error) << "nt_set_timer_resolution_min() failed even though nt_set_timer_resolution_max() succeeded";
      }
    }
    else {
      timeEndPeriod(1);
    }

    // Disable MMCSS scheduling for DWM
    DwmEnableMMCSS(false);

    // Closing our WLAN client handle will undo our optimizations
    if (wlan_handle != nullptr) {
      fn_WlanCloseHandle(wlan_handle, nullptr);
      wlan_handle = nullptr;
    }

    // Restore Mouse Keys back to the previous settings if we turned it on
    if (enabled_mouse_keys) {
      enabled_mouse_keys = false;
      if (!SystemParametersInfoW(SPI_SETMOUSEKEYS, 0, &previous_mouse_keys_state, 0)) {
        auto winerr = GetLastError();
        BOOST_LOG(warning) << "Unable to restore original state of Mouse Keys: "sv << winerr;
      }
    }
  }

  void
  enter_away_mode() {
    if (away_mode_active.exchange(true)) {
      BOOST_LOG(debug) << "Already in Away Mode"sv;
      return;
    }

    BOOST_LOG(info) << "Entering Away Mode - display off, system stays running"sv;

    // Set Away Mode: intercept system sleep requests and keep system running.
    // ES_AWAYMODE_REQUIRED: system enters away mode instead of sleep when idle or sleep is requested
    // ES_SYSTEM_REQUIRED: prevent system idle timeout from triggering sleep
    // ES_CONTINUOUS: keep these flags in effect until explicitly cleared
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_AWAYMODE_REQUIRED);

    // Turn off the display to save power
    // SC_MONITORPOWER with lParam=2 turns off the monitor
    SendMessage(HWND_BROADCAST, WM_SYSCOMMAND, SC_MONITORPOWER, 2);

    BOOST_LOG(info) << "Away Mode active - display off, Sunshine continues listening for connections"sv;
  }

  void
  exit_away_mode() {
    if (!away_mode_active.exchange(false)) {
      return;  // Not in Away Mode
    }

    BOOST_LOG(info) << "Exiting Away Mode - restoring display"sv;

    // Clear all power flags to return to default system behavior
    SetThreadExecutionState(ES_CONTINUOUS);

    // Wake up the display by simulating mouse movement
    // This is more reliable than SC_MONITORPOWER with lParam=-1
    INPUT input = {};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = MOUSEEVENTF_MOVE;
    input.mi.dx = 0;
    input.mi.dy = 0;
    SendInput(1, &input, sizeof(INPUT));

    // Also force display on via execution state
    SetThreadExecutionState(ES_DISPLAY_REQUIRED);

    BOOST_LOG(info) << "Away Mode deactivated - display restored"sv;
  }

  bool
  is_away_mode_active() {
    return away_mode_active.load();
  }

  bool
  system_sleep() {
    BOOST_LOG(info) << "Putting system to sleep (S3 suspend) via SetSuspendState API"sv;

    // Exit Away Mode first if active, otherwise SetSuspendState may be intercepted
    if (away_mode_active.load()) {
      exit_away_mode();
      // Small delay to ensure Away Mode flags are fully cleared
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    // SetSuspendState(bHibernate=FALSE, bForce=TRUE, bWakeupEventsDisabled=FALSE)
    // bHibernate=FALSE: enter S3 sleep (not S4 hibernate)
    // bForce=TRUE: force sleep even if apps haven't responded to sleep notification
    // bWakeupEventsDisabled=FALSE: allow wake events (WOL, keyboard, mouse, etc.)
    if (!SetSuspendState(FALSE, TRUE, FALSE)) {
      auto err = GetLastError();
      BOOST_LOG(error) << "SetSuspendState(sleep) failed: "sv << err;
      return false;
    }
    return true;
  }

  bool
  system_hibernate() {
    BOOST_LOG(info) << "Putting system to hibernate (S4) via SetSuspendState API"sv;

    if (away_mode_active.load()) {
      exit_away_mode();
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    // SetSuspendState(bHibernate=TRUE, bForce=TRUE, bWakeupEventsDisabled=FALSE)
    if (!SetSuspendState(TRUE, TRUE, FALSE)) {
      auto err = GetLastError();
      BOOST_LOG(error) << "SetSuspendState(hibernate) failed: "sv << err;
      return false;
    }
    return true;
  }

  void
  restart_on_exit() {
    STARTUPINFOEXW startup_info {};
    startup_info.StartupInfo.cb = sizeof(startup_info);

    WCHAR executable[MAX_PATH];
    if (GetModuleFileNameW(NULL, executable, ARRAYSIZE(executable)) == 0) {
      auto winerr = GetLastError();
      BOOST_LOG(fatal) << "Failed to get Sunshine path: "sv << winerr;
      return;
    }

    PROCESS_INFORMATION process_info;
    if (!CreateProcessW(executable,
          GetCommandLineW(),
          nullptr,
          nullptr,
          false,
          CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
          nullptr,
          nullptr,
          (LPSTARTUPINFOW) &startup_info,
          &process_info)) {
      auto winerr = GetLastError();
      BOOST_LOG(fatal) << "Unable to restart Sunshine: "sv << winerr;
      return;
    }

    CloseHandle(process_info.hProcess);
    CloseHandle(process_info.hThread);
  }

  void
  restart(std::string_view reason) {
    // Under the service the core exits with code 0 and the service starts it again: leave a note so the service knows the exit was asked for (it reports restarts that nobody asked for).
    // The note names this process (id and start time), so only the exit of this very core takes it.
    {
      const std::string word { restart_reason::normalize(reason) };
      sunshinesvc::lifecycle::note_restart_request(appdata() / "telemetry", sunshinesvc::lifecycle::unix_ms(), word.c_str(), GetCurrentProcessId(), sunshinesvc::lifecycle::process_start_unix_ms(GetCurrentProcess()));
    }
    // If we're running standalone, we have to respawn ourselves via CreateProcess().
    // If we're running from the service, we should just exit and let it respawn us.
    if (GetConsoleWindow() != NULL) {
      // Avoid racing with the new process by waiting until we're exiting to start it.
      atexit(restart_on_exit);
    }

    // We use an async exit call here because we can't block the HTTP thread or we'll hang shutdown.
    lifetime::exit_sunshine(0, true);
  }

  int
  set_env(const std::string &name, const std::string &value) {
    return _putenv_s(name.c_str(), value.c_str());
  }

  int
  unset_env(const std::string &name) {
    return _putenv_s(name.c_str(), "");
  }

  struct enum_wnd_context_t {
    std::set<DWORD> process_ids;
    bool requested_exit;
  };

  static BOOL CALLBACK
  prgrp_enum_windows(HWND hwnd, LPARAM lParam) {
    auto enum_ctx = (enum_wnd_context_t *) lParam;

    // Find the owner PID of this window
    DWORD wnd_process_id;
    if (!GetWindowThreadProcessId(hwnd, &wnd_process_id)) {
      // Continue enumeration
      return TRUE;
    }

    // Check if this window is owned by a process we want to terminate
    if (enum_ctx->process_ids.find(wnd_process_id) != enum_ctx->process_ids.end()) {
      // Send an async WM_CLOSE message to this window
      if (SendNotifyMessageW(hwnd, WM_CLOSE, 0, 0)) {
        BOOST_LOG(debug) << "Sent WM_CLOSE to PID: "sv << wnd_process_id;
        enum_ctx->requested_exit = true;
      }
      else {
        auto error = GetLastError();
        BOOST_LOG(warning) << "Failed to send WM_CLOSE to PID ["sv << wnd_process_id << "]: " << error;
      }
    }

    // Continue enumeration
    return TRUE;
  }

  bool
  request_process_group_exit(std::uintptr_t native_handle) {
    auto job_handle = (HANDLE) native_handle;

    // Get list of all processes in our job object
    bool success;
    DWORD required_length = sizeof(JOBOBJECT_BASIC_PROCESS_ID_LIST);
    auto process_id_list = (PJOBOBJECT_BASIC_PROCESS_ID_LIST) calloc(1, required_length);
    auto fg = util::fail_guard([&process_id_list]() {
      free(process_id_list);
    });
    while (!(success = QueryInformationJobObject(job_handle, JobObjectBasicProcessIdList,
               process_id_list, required_length, &required_length)) &&
           GetLastError() == ERROR_MORE_DATA) {
      free(process_id_list);
      process_id_list = (PJOBOBJECT_BASIC_PROCESS_ID_LIST) calloc(1, required_length);
      if (!process_id_list) {
        return false;
      }
    }

    if (!success) {
      auto err = GetLastError();
      BOOST_LOG(warning) << "Failed to enumerate processes in group: "sv << err;
      return false;
    }
    else if (process_id_list->NumberOfProcessIdsInList == 0) {
      // If all processes are already dead, treat it as a success
      return true;
    }

    enum_wnd_context_t enum_ctx = {};
    enum_ctx.requested_exit = false;
    for (DWORD i = 0; i < process_id_list->NumberOfProcessIdsInList; i++) {
      enum_ctx.process_ids.emplace(process_id_list->ProcessIdList[i]);
    }

    // Enumerate all windows belonging to processes in the list
    EnumWindows(prgrp_enum_windows, (LPARAM) &enum_ctx);

    // Return success if we told at least one window to close
    return enum_ctx.requested_exit;
  }

  bool
  process_group_running(std::uintptr_t native_handle) {
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION accounting_info;

    if (!QueryInformationJobObject((HANDLE) native_handle, JobObjectBasicAccountingInformation, &accounting_info, sizeof(accounting_info), nullptr)) {
      auto err = GetLastError();
      BOOST_LOG(error) << "Failed to get job accounting info: "sv << err;
      return false;
    }

    return accounting_info.ActiveProcesses != 0;
  }

  SOCKADDR_IN
  to_sockaddr(boost::asio::ip::address_v4 address, uint16_t port) {
    SOCKADDR_IN saddr_v4 = {};

    saddr_v4.sin_family = AF_INET;
    saddr_v4.sin_port = htons(port);

    auto addr_bytes = address.to_bytes();
    memcpy(&saddr_v4.sin_addr, addr_bytes.data(), sizeof(saddr_v4.sin_addr));

    return saddr_v4;
  }

  SOCKADDR_IN6
  to_sockaddr(boost::asio::ip::address_v6 address, uint16_t port) {
    SOCKADDR_IN6 saddr_v6 = {};

    saddr_v6.sin6_family = AF_INET6;
    saddr_v6.sin6_port = htons(port);
    saddr_v6.sin6_scope_id = address.scope_id();

    auto addr_bytes = address.to_bytes();
    memcpy(&saddr_v6.sin6_addr, addr_bytes.data(), sizeof(saddr_v6.sin6_addr));

    return saddr_v6;
  }

  // --- Source address pinning resilience (handles host NIC IP changes mid-stream) ---
  //
  // The video transport pins a fixed source IP via IP_PKTINFO/IPV6_PKTINFO on every
  // packet (to ensure correct routing on multi-homed hosts). If the host's interface
  // IP changes during a stream (DHCP renewal, Wi-Fi reconnect, VPN toggle, sleep/wake,
  // energy-efficient-ethernet blips, etc.), that pinned source address becomes invalid
  // and WSASendMsg() fails with WSAEINVAL on every send, flooding the log and dropping
  // all media traffic until the client gives up.
  //
  // To stay resilient we remember the source address that WSASendMsg() rejected and stop
  // pinning it, so the OS picks one by routing. The record is kept per address rather than
  // as one process-wide switch: a session established before the network change keeps its
  // stale localAddress and keeps falling back, while a session established after it pins its
  // fresh address normally. The address-change notification usually arrives before the first
  // rejected send, so it cannot be what re-enables pinning; instead the records are dropped
  // on every later address table change, and an address that came back is pinned again after
  // at most one more rejected send.
  //
  // The records live in a small table of atomic slots, so the per-packet check never takes a
  // lock. An IPv4 address is stored as its 32 bits, an IPv6 address as a 64-bit hash of its
  // 16 bytes with the top bit set (a collision only costs one address the pinning); zero is
  // an empty slot. A streaming host never has more stale addresses than slots. If it had,
  // pinning is given up for every session until the next address table change: evicting a
  // recorded address would make two stale addresses alternate on one slot and fail every send.
  static constexpr std::size_t invalid_source_slot_count = 4;
  static std::atomic<std::uint64_t> invalid_source_slots[invalid_source_slot_count] {};
  static std::atomic<bool> invalid_source_overflow { false };
  // Readers never take this lock; every mutation of the table and of the flag does, which
  // makes their interleavings benign. Readers use relaxed loads and can act on a moment-old
  // view, which never breaks anything: an address is recorded because its sends already fail,
  // so pinning it a little longer loses nothing, and staying unpinned a little longer only
  // forgoes source selection that OS routing handles anyway.
  static std::mutex invalid_sources_mutex;

  static std::uint64_t
  source_key(const boost::asio::ip::address &address) {
    if (address.is_v4()) {
      const auto bytes = address.to_v4().to_bytes();
      return (std::uint64_t { bytes[0] } << 24) | (std::uint64_t { bytes[1] } << 16) |
             (std::uint64_t { bytes[2] } << 8) | std::uint64_t { bytes[3] };
    }

    std::uint64_t hash = 0xcbf29ce484222325ull;  // FNV-1a
    for (const auto byte : address.to_v6().to_bytes()) {
      hash = (hash ^ byte) * 0x100000001b3ull;
    }
    return hash | (std::uint64_t { 1 } << 63);
  }

  static bool
  is_recorded_source(std::uint64_t key) {
    for (const auto &slot : invalid_source_slots) {
      if (slot.load(std::memory_order_relaxed) == key) return true;
    }
    return false;
  }

  // Whether to add the PKTINFO control message. Skipped when pinning is disabled or
  // the source address is unspecified or known to be invalid (the OS chooses the source).
  static bool
  should_pin_source_address(const boost::asio::ip::address &addr) {
    return !addr.is_unspecified() && !invalid_source_overflow.load(std::memory_order_relaxed) &&
           !is_recorded_source(source_key(addr));
  }

  // Writes an IP_PKTINFO / IPV6_PKTINFO control message into cm that pins the source
  // address (letting the OS pick the interface via ipi_ifindex=0). Returns the number
  // of control-buffer bytes consumed (WSA_CMSG_SPACE for the option).
  static ULONG
  write_source_pktinfo(WSACMSGHDR *cm, const boost::asio::ip::address &source_address) {
    if (source_address.is_v6()) {
      IN6_PKTINFO pktInfo;

      SOCKADDR_IN6 saddr_v6 = to_sockaddr(source_address.to_v6(), 0);
      pktInfo.ipi6_addr = saddr_v6.sin6_addr;
      pktInfo.ipi6_ifindex = 0;

      cm->cmsg_level = IPPROTO_IPV6;
      cm->cmsg_type = IPV6_PKTINFO;
      cm->cmsg_len = WSA_CMSG_LEN(sizeof(pktInfo));
      memcpy(WSA_CMSG_DATA(cm), &pktInfo, sizeof(pktInfo));
      return WSA_CMSG_SPACE(sizeof(pktInfo));
    }
    else {
      IN_PKTINFO pktInfo;

      SOCKADDR_IN saddr_v4 = to_sockaddr(source_address.to_v4(), 0);
      pktInfo.ipi_addr = saddr_v4.sin_addr;
      pktInfo.ipi_ifindex = 0;

      cm->cmsg_level = IPPROTO_IP;
      cm->cmsg_type = IP_PKTINFO;
      cm->cmsg_len = WSA_CMSG_LEN(sizeof(pktInfo));
      memcpy(WSA_CMSG_DATA(cm), &pktInfo, sizeof(pktInfo));
      return WSA_CMSG_SPACE(sizeof(pktInfo));
    }
  }

  // Rate-limited logging for the WSASendMsg() failure flood (up to 3x per video frame).
  // Emits at most one line per second and reports how many were suppressed.
  static void
  log_wsasendmsg_failure(int winerr) {
    static std::atomic<int64_t> last_log_ms { 0 };
    static std::atomic<uint64_t> suppressed { 0 };

    auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch())
                    .count();
    auto prev = last_log_ms.load(std::memory_order_relaxed);
    if (now_ms - prev >= 1000 &&
        last_log_ms.compare_exchange_strong(prev, now_ms)) {
      auto dropped = suppressed.exchange(0);
      if (dropped) {
        BOOST_LOG(warning) << "WSASendMsg() failed: "sv << winerr
                           << " ("sv << dropped << " similar errors suppressed in the last second)"sv;
      }
      else {
        BOOST_LOG(warning) << "WSASendMsg() failed: "sv << winerr;
      }
    }
    else {
      suppressed.fetch_add(1, std::memory_order_relaxed);
    }
  }

  // Called when WSASendMsg() fails. If the pinned source address is no longer valid
  // (WSAEINVAL), record it so subsequent sends from it fall back to OS routing.
  static void
  handle_wsasendmsg_failure(int winerr, const boost::asio::ip::address &source) {
    if (winerr == WSAEINVAL && !source.is_unspecified()) {
      const auto key = source_key(source);
      bool recorded = false;
      bool give_up = false;
      {
        std::lock_guard lock { invalid_sources_mutex };
        if (!is_recorded_source(key)) {
          for (auto &slot : invalid_source_slots) {
            if (slot.load(std::memory_order_relaxed) == 0) {
              slot.store(key, std::memory_order_relaxed);
              recorded = true;
              break;
            }
          }
          // Every slot holds a stale address. Evicting one would make two stale addresses
          // alternate on its slot and fail every send, so stop pinning for every session
          // until the next address table change empties the table again.
          give_up = !recorded && !invalid_source_overflow.exchange(true, std::memory_order_relaxed);
        }
      }
      if (recorded) {
        BOOST_LOG(warning) << "Pinned source address "sv << source << " is no longer valid (likely a host network change); "
                                                                      "letting the OS choose the source address for it"sv;
      }
      else if (give_up) {
        BOOST_LOG(warning) << "Source address pinning gave up after "sv << invalid_source_slot_count
                           << " rejected source addresses; letting the OS choose for every session"sv;
      }
    }
    log_wsasendmsg_failure(winerr);
  }

  // Network address change watcher: when the host's unicast address table changes,
  // forget the rejected source addresses so pinning is retried once the network has
  // stabilized (an address that is still invalid is recorded again by the next send).
  static void NETIOAPI_API_
  on_unicast_address_change(PVOID, PMIB_UNICASTIPADDRESS_ROW, MIB_NOTIFICATION_TYPE) {
    bool any = false;
    {
      std::lock_guard lock { invalid_sources_mutex };
      any = invalid_source_overflow.exchange(false, std::memory_order_relaxed);
      for (auto &slot : invalid_source_slots) {
        any = slot.exchange(0, std::memory_order_relaxed) != 0 || any;
      }
    }
    if (!any) return;

    BOOST_LOG(info) << "Host network address change detected; retrying source address pinning"sv;
  }

  // Lazily register the address-change watcher on first send. The notification handle
  // is intentionally leaked for the lifetime of the process.
  static void
  ensure_address_change_watcher() {
    static std::once_flag once;
    std::call_once(once, []() {
      HANDLE handle = nullptr;
      auto err = NotifyUnicastIpAddressChange(AF_UNSPEC, on_unicast_address_change, nullptr, FALSE, &handle);
      if (err != NO_ERROR) {
        BOOST_LOG(warning) << "NotifyUnicastIpAddressChange() failed: "sv << err;
      }
    });
  }

  // MS-SOCKADDR-INET-20261120 (Members): share IPv4/IPv6 destination storage.
  static void
  set_send_destination(WSAMSG &msg, SOCKADDR_INET &destination, const boost::asio::ip::address &address, uint16_t port) {
    msg.name = reinterpret_cast<PSOCKADDR>(&destination);
    if (address.is_v6()) {
      destination.Ipv6 = to_sockaddr(address.to_v6(), port);
      msg.namelen = sizeof(destination.Ipv6);
    }
    else {
      destination.Ipv4 = to_sockaddr(address.to_v4(), port);
      msg.namelen = sizeof(destination.Ipv4);
    }
  }

  // Use UDP segmentation offload if it is supported by the OS. If the NIC is capable, this will use
  // hardware acceleration to reduce CPU usage (MS-UDP-USO-20261120, Overview).
  bool
  send_batch(batched_send_info_t &send_info) {
    ensure_address_change_watcher();

    WSAMSG msg;

    SOCKADDR_INET destination;
    set_send_destination(msg, destination, send_info.target_address, send_info.target_port);

    auto const max_bufs_per_msg = send_info.payload_buffers.size() + (send_info.headers ? 1 : 0);

    // One buffer list per sending thread, reused by every batch: no allocation per send once it has grown.
    static thread_local std::vector<WSABUF> bufs;
    bufs.resize((send_info.headers ? send_info.block_count : 1) * max_bufs_per_msg);
    DWORD bufcount = 0;
    if (send_info.headers) {
      // Interleave buffers for headers and payloads
      for (auto i = 0; i < send_info.block_count; i++) {
        bufs[bufcount].buf = (char *) &send_info.headers[(send_info.block_offset + i) * send_info.header_size];
        bufs[bufcount].len = send_info.header_size;
        bufcount++;
        auto payload_desc = send_info.buffer_for_payload_offset((send_info.block_offset + i) * send_info.payload_size);
        bufs[bufcount].buf = (char *) payload_desc.buffer;
        bufs[bufcount].len = send_info.payload_size;
        bufcount++;
      }
    }
    else {
      // Translate buffer descriptors into WSABUFs
      auto payload_offset = send_info.block_offset * send_info.payload_size;
      auto payload_length = payload_offset + (send_info.block_count * send_info.payload_size);
      while (payload_offset < payload_length) {
        auto payload_desc = send_info.buffer_for_payload_offset(payload_offset);
        bufs[bufcount].buf = (char *) payload_desc.buffer;
        bufs[bufcount].len = std::min(payload_desc.size, payload_length - payload_offset);
        payload_offset += bufs[bufcount].len;
        bufcount++;
      }
    }

    msg.lpBuffers = bufs.data();
    msg.dwBufferCount = bufcount;
    msg.dwFlags = 0;

    // At most, one DWORD option and one PKTINFO option
    char cmbuf[WSA_CMSG_SPACE(sizeof(DWORD)) +
               std::max(WSA_CMSG_SPACE(sizeof(IN6_PKTINFO)), WSA_CMSG_SPACE(sizeof(IN_PKTINFO)))] = {};
    ULONG cmbuflen = 0;

    msg.Control.buf = cmbuf;
    msg.Control.len = sizeof(cmbuf);

    WSACMSGHDR *cm = WSA_CMSG_FIRSTHDR(&msg);
    bool have_cmsg = false;

    // Only pin the source address while it is known to be valid. If a prior send failed
    // with WSAEINVAL (e.g. the host's interface IP changed), we skip PKTINFO and let the
    // OS pick the source interface so the stream keeps flowing.
    if (should_pin_source_address(send_info.source_address)) {
      cmbuflen += write_source_pktinfo(cm, send_info.source_address);
      have_cmsg = true;
    }

    if (send_info.block_count > 1) {
      cmbuflen += WSA_CMSG_SPACE(sizeof(DWORD));

      // The USO option becomes the first control message if PKTINFO was skipped.
      cm = have_cmsg ? WSA_CMSG_NXTHDR(&msg, cm) : WSA_CMSG_FIRSTHDR(&msg);
      cm->cmsg_level = IPPROTO_UDP;
      cm->cmsg_type = UDP_SEND_MSG_SIZE;
      cm->cmsg_len = WSA_CMSG_LEN(sizeof(DWORD));
      *((DWORD *) WSA_CMSG_DATA(cm)) = send_info.header_size + send_info.payload_size;
    }

    // WSASendMsg() rejects a non-null Control.buf with a zero Control.len (WSAEFAULT, verified
    // on Windows 11 with a dual-stack and an IPv4-only socket), so "no control message" is
    // expressed as a null buffer. With pinning disabled and a single block this is the
    // fallback shape of every send.
    msg.Control.buf = cmbuflen > 0 ? cmbuf : nullptr;
    msg.Control.len = cmbuflen;

    // If USO is not supported, this will fail and the caller will fall back to unbatched sends.
    // We intentionally do NOT treat a batch failure as a source-pinning failure, because an
    // unsupported-USO error is indistinguishable from an invalid-source error here; the
    // self-heal logic lives in the unbatched send() fallback path instead.
    DWORD bytes_sent;
    // MS-WSASENDMSG-20261120 (Return value): a would-block batch was not accepted.
    const bool sent = WSASendMsg((SOCKET) send_info.native_socket, &msg, 0, &bytes_sent, nullptr, nullptr) != SOCKET_ERROR;
    send_info.would_block = !sent && WSAGetLastError() == WSAEWOULDBLOCK;
    return sent;
  }

  bool
  send(send_info_t &send_info) {
    ensure_address_change_watcher();

    WSAMSG msg;

    SOCKADDR_INET destination;
    set_send_destination(msg, destination, send_info.target_address, send_info.target_port);

    WSABUF bufs[2];
    DWORD bufcount = 0;
    if (send_info.header) {
      bufs[bufcount].buf = (char *) send_info.header;
      bufs[bufcount].len = send_info.header_size;
      bufcount++;
    }
    bufs[bufcount].buf = (char *) send_info.payload;
    bufs[bufcount].len = send_info.payload_size;
    bufcount++;

    msg.lpBuffers = bufs;
    msg.dwBufferCount = bufcount;
    msg.dwFlags = 0;

    char cmbuf[std::max(WSA_CMSG_SPACE(sizeof(IN6_PKTINFO)), WSA_CMSG_SPACE(sizeof(IN_PKTINFO)))] = {};
    ULONG cmbuflen = 0;

    msg.Control.buf = cmbuf;
    msg.Control.len = sizeof(cmbuf);

    // Only pin the source address while it is known to be valid. If a prior send failed
    // with WSAEINVAL (e.g. the host's interface IP changed), we skip PKTINFO and let the
    // OS pick the source interface so the stream keeps flowing.
    if (should_pin_source_address(send_info.source_address)) {
      cmbuflen += write_source_pktinfo(WSA_CMSG_FIRSTHDR(&msg), send_info.source_address);
    }

    // See send_batch(): a zero-length control message must carry a null buffer.
    msg.Control.buf = cmbuflen > 0 ? cmbuf : nullptr;
    msg.Control.len = cmbuflen;

    DWORD bytes_sent;
    const bool sent = WSASendMsg((SOCKET) send_info.native_socket, &msg, 0, &bytes_sent, nullptr, nullptr) != SOCKET_ERROR;
    const auto error = sent ? 0 : WSAGetLastError();
    send_info.would_block = error == WSAEWOULDBLOCK;
    if (!sent && !send_info.would_block) handle_wsasendmsg_failure(error, send_info.source_address);
    return sent;
  }

  class qos_t: public deinit_t {
  public:
    qos_t(QOS_FLOWID flow_id):
        flow_id(flow_id) {}

    virtual ~qos_t() {
      if (!fn_QOSRemoveSocketFromFlow(qos_handle, (SOCKET) NULL, flow_id, 0)) {
        auto winerr = GetLastError();
        BOOST_LOG(warning) << "QOSRemoveSocketFromFlow() failed: "sv << winerr;
      }
    }

  private:
    QOS_FLOWID flow_id;
  };

  /**
   * @brief Enables QoS on the given socket for traffic to the specified destination.
   * @param native_socket The native socket handle.
   * @param address The destination address for traffic sent on this socket.
   * @param port The destination port for traffic sent on this socket.
   * @param data_type The type of traffic sent on this socket.
   * @param dscp_tagging Specifies whether to enable DSCP tagging on outgoing traffic.
   */
  std::unique_ptr<deinit_t>
  enable_socket_qos(uintptr_t native_socket, boost::asio::ip::address &address, uint16_t port, qos_data_type_e data_type, bool dscp_tagging) {
    SOCKADDR_IN saddr_v4;
    SOCKADDR_IN6 saddr_v6;
    PSOCKADDR dest_addr;
    bool using_connect_hack = false;

    // Windows doesn't support any concept of traffic priority without DSCP tagging
    if (!dscp_tagging) {
      return nullptr;
    }

    static std::once_flag load_qwave_once_flag;
    std::call_once(load_qwave_once_flag, []() {
      // qWAVE is not installed by default on Windows Server, so we load it dynamically
      HMODULE qwave = LoadLibraryExA("qwave.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
      if (!qwave) {
        BOOST_LOG(debug) << "qwave.dll is not available on this OS"sv;
        return;
      }

      fn_QOSCreateHandle = (decltype(fn_QOSCreateHandle)) GetProcAddress(qwave, "QOSCreateHandle");
      fn_QOSAddSocketToFlow = (decltype(fn_QOSAddSocketToFlow)) GetProcAddress(qwave, "QOSAddSocketToFlow");
      fn_QOSRemoveSocketFromFlow = (decltype(fn_QOSRemoveSocketFromFlow)) GetProcAddress(qwave, "QOSRemoveSocketFromFlow");

      if (!fn_QOSCreateHandle || !fn_QOSAddSocketToFlow || !fn_QOSRemoveSocketFromFlow) {
        BOOST_LOG(error) << "qwave.dll is missing exports?"sv;

        fn_QOSCreateHandle = nullptr;
        fn_QOSAddSocketToFlow = nullptr;
        fn_QOSRemoveSocketFromFlow = nullptr;

        FreeLibrary(qwave);
        return;
      }

      QOS_VERSION qos_version { 1, 0 };
      if (!fn_QOSCreateHandle(&qos_version, &qos_handle)) {
        auto winerr = GetLastError();
        BOOST_LOG(warning) << "QOSCreateHandle() failed: "sv << winerr;
        return;
      }
    });

    // If qWAVE is unavailable, just return
    if (!fn_QOSAddSocketToFlow || !qos_handle) {
      return nullptr;
    }

    auto disconnect_fg = util::fail_guard([&]() {
      if (using_connect_hack) {
        SOCKADDR_IN6 empty = {};
        empty.sin6_family = AF_INET6;
        if (connect((SOCKET) native_socket, (PSOCKADDR) &empty, sizeof(empty)) < 0) {
          auto wsaerr = WSAGetLastError();
          BOOST_LOG(error) << "qWAVE dual-stack workaround failed: "sv << wsaerr;
        }
      }
    });

    if (address.is_v6()) {
      auto address_v6 = address.to_v6();

      saddr_v6 = to_sockaddr(address_v6, port);
      dest_addr = (PSOCKADDR) &saddr_v6;

      // qWAVE doesn't properly support IPv4-mapped IPv6 addresses, nor does it
      // correctly support IPv4 addresses on a dual-stack socket (despite MSDN's
      // claims to the contrary). To get proper QoS tagging when hosting in dual
      // stack mode, we will temporarily connect() the socket to allow qWAVE to
      // successfully initialize a flow, then disconnect it again so WSASendMsg()
      // works later on.
      if (address_v6.is_v4_mapped()) {
        if (connect((SOCKET) native_socket, (PSOCKADDR) &saddr_v6, sizeof(saddr_v6)) < 0) {
          auto wsaerr = WSAGetLastError();
          BOOST_LOG(error) << "qWAVE dual-stack workaround failed: "sv << wsaerr;
        }
        else {
          BOOST_LOG(debug) << "Using qWAVE connect() workaround for QoS tagging"sv;
          using_connect_hack = true;
          dest_addr = nullptr;
        }
      }
    }
    else {
      saddr_v4 = to_sockaddr(address.to_v4(), port);
      dest_addr = (PSOCKADDR) &saddr_v4;
    }

    QOS_TRAFFIC_TYPE traffic_type;
    switch (data_type) {
      case qos_data_type_e::audio:
        traffic_type = QOSTrafficTypeVoice;
        break;
      case qos_data_type_e::video:
        traffic_type = QOSTrafficTypeAudioVideo;
        break;
      default:
        BOOST_LOG(error) << "Unknown traffic type: "sv << (int) data_type;
        return nullptr;
    }

    QOS_FLOWID flow_id = 0;
    if (!fn_QOSAddSocketToFlow(qos_handle, (SOCKET) native_socket, dest_addr, traffic_type, QOS_NON_ADAPTIVE_FLOW, &flow_id)) {
      auto winerr = GetLastError();
      BOOST_LOG(warning) << "QOSAddSocketToFlow() failed: "sv << winerr;
      return nullptr;
    }

    return std::make_unique<qos_t>(flow_id);
  }
  int64_t
  qpc_counter() {
    LARGE_INTEGER performance_counter;
    if (QueryPerformanceCounter(&performance_counter)) return performance_counter.QuadPart;
    return 0;
  }

  namespace {
    std::chrono::nanoseconds
    qpc_tick_magnitude_to_duration(std::uint64_t tick_magnitude, bool negative, int64_t frequency) {
      if (frequency <= 0) {
        return {};
      }

      constexpr std::uint64_t nanoseconds_per_second = std::nano::den;
      constexpr std::uint64_t positive_limit = std::numeric_limits<int64_t>::max();
      constexpr std::uint64_t negative_limit = positive_limit + 1;
      const std::uint64_t result_limit = negative ? negative_limit : positive_limit;
      const auto unsigned_frequency = static_cast<std::uint64_t>(frequency);

      const auto whole_seconds = tick_magnitude / unsigned_frequency;
      const auto remaining_ticks = tick_magnitude % unsigned_frequency;
      if (whole_seconds > result_limit / nanoseconds_per_second) {
        return negative ? std::chrono::nanoseconds::min() : std::chrono::nanoseconds::max();
      }

      const auto whole_nanoseconds = whole_seconds * nanoseconds_per_second;
      std::uint64_t remaining_nanoseconds;
      if (remaining_ticks <= std::numeric_limits<std::uint64_t>::max() / nanoseconds_per_second) {
        remaining_nanoseconds = remaining_ticks * nanoseconds_per_second / unsigned_frequency;
      }
      else {
        // QueryPerformanceFrequency is far below this branch in practice. Keep
        // the fallback bounded for synthetic inputs that cannot be multiplied safely.
        remaining_nanoseconds = std::min<std::uint64_t>(
          static_cast<std::uint64_t>(
            static_cast<long double>(remaining_ticks) * nanoseconds_per_second /
            static_cast<long double>(unsigned_frequency)),
          nanoseconds_per_second - 1);
      }

      if (remaining_nanoseconds > result_limit - whole_nanoseconds) {
        return negative ? std::chrono::nanoseconds::min() : std::chrono::nanoseconds::max();
      }

      const auto nanosecond_magnitude = whole_nanoseconds + remaining_nanoseconds;
      if (!negative) {
        return std::chrono::nanoseconds { static_cast<int64_t>(nanosecond_magnitude) };
      }
      if (nanosecond_magnitude == negative_limit) {
        return std::chrono::nanoseconds::min();
      }
      return std::chrono::nanoseconds { -static_cast<int64_t>(nanosecond_magnitude) };
    }
  }  // namespace

  std::chrono::nanoseconds
  qpc_ticks_to_duration(int64_t ticks, int64_t frequency) {
    const bool negative = ticks < 0;
    const auto tick_magnitude = negative ?
                                  std::uint64_t { 0 } - static_cast<std::uint64_t>(ticks) :
                                  static_cast<std::uint64_t>(ticks);
    return qpc_tick_magnitude_to_duration(tick_magnitude, negative, frequency);
  }

  std::chrono::nanoseconds
  qpc_time_difference(int64_t performance_counter1, int64_t performance_counter2) {
    static const int64_t frequency = []() {
      LARGE_INTEGER qpc_frequency;
      if (!QueryPerformanceFrequency(&qpc_frequency) || qpc_frequency.QuadPart <= 0) {
        return int64_t { 0 };
      }
      return qpc_frequency.QuadPart;
    }();

    const bool negative = performance_counter1 < performance_counter2;
    const auto tick_magnitude = negative ?
                                  static_cast<std::uint64_t>(performance_counter2) - static_cast<std::uint64_t>(performance_counter1) :
                                  static_cast<std::uint64_t>(performance_counter1) - static_cast<std::uint64_t>(performance_counter2);
    return qpc_tick_magnitude_to_duration(tick_magnitude, negative, frequency);
  }

  std::string
  format_message_utf8(DWORD message_id, DWORD language_id) {
    // HRESULT_FROM_WIN32 keeps the Win32 code in the low word; the system
    // message table is indexed by that code, not by the full HRESULT.
    DWORD table_id = message_id;
    if ((message_id & 0xFFFF0000u) == 0x80070000u) {
      table_id = message_id & 0xFFFFu;
    }

    wchar_t stack_buffer[1024];
    DWORD length = FormatMessageW(
      FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
      nullptr,
      table_id,
      language_id,
      stack_buffer,
      static_cast<DWORD>(std::size(stack_buffer)),
      nullptr);

    std::wstring message;
    if (length > 0) {
      message.assign(stack_buffer, length);
    }
    else {
      LPWSTR allocated = nullptr;
      length = FormatMessageW(
        FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS | FORMAT_MESSAGE_ALLOCATE_BUFFER,
        nullptr,
        table_id,
        language_id,
        reinterpret_cast<LPWSTR>(&allocated),
        1024,
        nullptr);
      if (length > 0 && allocated != nullptr) {
        message.assign(allocated, length);
        LocalFree(allocated);
      }
    }

    while (!message.empty() && (message.back() == L'\r' || message.back() == L'\n' || message.back() == L' ' || message.back() == L'\t')) {
      message.pop_back();
    }
    if (message.empty()) {
      std::ostringstream fallback;
      fallback << "unknown system message 0x" << std::hex << std::uppercase << message_id;
      return fallback.str();
    }
    return to_utf8(message);
  }

  std::string
  get_host_name() {
    WCHAR hostname[256];
    if (GetHostNameW(hostname, ARRAYSIZE(hostname)) == SOCKET_ERROR) {
      BOOST_LOG(error) << "GetHostNameW() failed: "sv << WSAGetLastError();
      return "Sunshine"s;
    }
    return to_utf8(hostname);
  }

  class win32_high_precision_timer: public high_precision_timer {
  public:
    win32_high_precision_timer() {
      // Use CREATE_WAITABLE_TIMER_HIGH_RESOLUTION if supported (Windows 10 1809+)
      timer = CreateWaitableTimerEx(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
      if (!timer) {
        timer = CreateWaitableTimerEx(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
        if (!timer) {
          BOOST_LOG(error) << "Unable to create high_precision_timer, CreateWaitableTimerEx() failed: " << GetLastError();
        }
      }
    }

    ~win32_high_precision_timer() {
      if (timer) CloseHandle(timer);
    }

    void
    sleep_for(const std::chrono::nanoseconds &duration) override {
      if (!timer) {
        BOOST_LOG(error) << "Attempting high_precision_timer::sleep_for() with uninitialized timer";
        return;
      }
      if (duration < 0s) {
        BOOST_LOG(error) << "Attempting high_precision_timer::sleep_for() with negative duration";
        return;
      }
      if (duration > 5s) {
        BOOST_LOG(error) << "Attempting high_precision_timer::sleep_for() with unexpectedly large duration (>5s)";
        return;
      }

      LARGE_INTEGER due_time;
      due_time.QuadPart = duration.count() / -100;
      SetWaitableTimer(timer, &due_time, 0, nullptr, nullptr, false);
      WaitForSingleObject(timer, INFINITE);
    }

    operator bool() override {
      return timer != NULL;
    }

  private:
    HANDLE timer = NULL;
  };

  std::unique_ptr<high_precision_timer>
  create_high_precision_timer() {
    return std::make_unique<win32_high_precision_timer>();
  }

  bool
  fuzzy_match(const std::wstring &text, const std::wstring &pattern) {
    if (pattern.empty()) {
      return true;
    }
    if (text.empty()) {
      return false;
    }

    size_t pattern_idx = 0;
    for (wchar_t c : text) {
      if (c == pattern[pattern_idx]) {
        pattern_idx++;
        if (pattern_idx >= pattern.length()) {
          return true;  // All characters found in order
        }
      }
    }
    return false;  // Not all characters found
  }

  std::vector<std::wstring>
  split_words(const std::wstring &text) {
    std::vector<std::wstring> words;
    if (text.empty()) {
      return words;
    }

    // Use boost::algorithm::split with a predicate that checks for word separators
    boost::algorithm::split(
      words,
      text,
      [](wchar_t c) {
        return c == L' ' || c == L'-' || c == L'_' || c == L'.' || c == L':';
      },
      boost::algorithm::token_compress_on);  // Merge adjacent separators

    // Remove empty strings
    words.erase(
      std::remove_if(
        words.begin(),
        words.end(),
        [](const std::wstring &w) { return w.empty(); }),
      words.end());

    return words;
  }

  std::optional<bool>
  query_session_locked() {
    PWSTR buffer = nullptr;
    DWORD size = 0;
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION,
          WTSSessionInfoEx, &buffer, &size)) {
      return std::nullopt;
    }
    auto free_buffer = util::fail_guard([buffer]() { WTSFreeMemory(buffer); });

    if (size < sizeof(WTSINFOEXW)) {
      return std::nullopt;
    }
    const auto *info = reinterpret_cast<const WTSINFOEXW *>(buffer);
    if (info->Level != 1) {
      return std::nullopt;
    }
    // Windows 7 / Server 2008 R2 report these two values inverted; Sunshine requires Windows 10+.
    switch (info->Data.WTSInfoExLevel1.SessionFlags) {
      case WTS_SESSIONSTATE_LOCK:
        return true;
      case WTS_SESSIONSTATE_UNLOCK:
        return false;
      default:
        return std::nullopt;
    }
  }
}  // namespace platf
