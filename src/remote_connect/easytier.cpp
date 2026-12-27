#include "easytier.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address_v4.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/process/v1.hpp>
#include <openssl/evp.h>
#include <nlohmann/json.hpp>

#ifdef _WIN32
  #include <winsock2.h>
  #include <iphlpapi.h>
  #include <windows.h>
  #include <aclapi.h>
  #include <sddl.h>
  #include <shlobj.h>
  #include <boost/process/v1/windows.hpp>

#include "windows_service_job.h"
#endif

#include "core_config.h"
#include "peer_url.h"
#include "protected_file.h"
#include "src/file_handler.h"
#include "src/file_mapping/file_mapping_base64.h"
#include "src/logging.h"
#include "src/network.h"
#include "src/nvhttp.h"
#include "src/platform/common.h"
#include "src/platform/run_command.h"
#include "src/process.h"
#include "src/rtsp.h"
#include "src/stream.h"
#include "src/utility.h"
#include "src/uuid.h"

using namespace std::literals;

namespace remote_connect::easytier {
  namespace {
    namespace fs = std::filesystem;

#ifdef _WIN32
    fs::path
    config_path() {
      return state_directory() / "remote-connect.toml";
    }

    // The core's credential file: the authorized device keys, written when
    // the core starts and replaced atomically for live authorization changes.
    fs::path
    credential_path() {
      return state_directory() / "remote-credentials.json";
    }

    std::wstring
    credential_reload_event_name(const std::wstring &service_job) {
      // A service-owned core runs in session 0, even when Sunshine runs in a user session.
      if (!service_job.empty()) return service_job + L"-credentials";
      const auto id = uuid_util::uuid_t::generate().string();
      return L"Local\\Sunshine-EasyTier-Credential-" + std::wstring(id.begin(), id.end());
    }

    constexpr std::array runtime_components {
      L"easytier-core.exe",
  #ifndef SUNSHINE_BUNDLED_STRICT_EASYTIER
      L"Packet.dll",
      L"WinDivert64.sys",
  #endif
      L"wintun.dll",
    };

    constexpr std::string_view runtime_digests =
  #ifdef SUNSHINE_STRICT_EASYTIER_DIGESTS
      SUNSHINE_STRICT_EASYTIER_DIGESTS;
  #else
      "";
  #endif

    fs::path
    core_directory() {
  #ifdef SUNSHINE_BUNDLED_STRICT_EASYTIER
      return platf::appdata().parent_path() / L"tools" / L"foundation-easytier";
  #else
      PWSTR program_files = nullptr;
      const auto result = SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &program_files);
      std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> folder(program_files, CoTaskMemFree);
      if (FAILED(result) || !folder) return {};

      return fs::path(folder.get()) / L"foundation-easytier";
  #endif
    }

    fs::path
    find_core() {
      if (runtime_digests.empty()) return {};
      const auto runtime_dir = core_directory();
      if (runtime_dir.empty() || !runtime_dir.is_absolute()) return {};
      for (const auto *component : runtime_components) {
        std::error_code error_code;
        if (!fs::is_regular_file(runtime_dir / component, error_code)) return {};
      }
      return runtime_dir / runtime_components.front();
    }

    std::optional<std::uint16_t>
    available_rpc_port() {
      boost::asio::io_context io;
      boost::asio::ip::tcp::acceptor acceptor(io);
      boost::system::error_code error;
      acceptor.open(boost::asio::ip::tcp::v4(), error);
      if (error) return std::nullopt;
      acceptor.bind({boost::asio::ip::address_v4::loopback(), 0}, error);
      if (error) return std::nullopt;
      const auto endpoint = acceptor.local_endpoint(error);
      if (error || endpoint.port() == 0) return std::nullopt;
      return endpoint.port();
    }

    bool
    plain_file_or_directory(HANDLE handle, bool directory) {
      BY_HANDLE_FILE_INFORMATION information {};
      return GetFileInformationByHandle(handle, &information) &&
             !(information.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
             bool(information.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == directory &&
             (directory || information.nNumberOfLinks == 1);
    }

    std::optional<core_config::public_key_t>
    file_digest(HANDLE file) {
      std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
      if (!ctx || EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1) return std::nullopt;
      std::array<unsigned char, 65536> buffer {};
      while (true) {
        DWORD received = 0;
        if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &received, nullptr)) return std::nullopt;
        if (received == 0) break;
        if (EVP_DigestUpdate(ctx.get(), buffer.data(), received) != 1) return std::nullopt;
      }
      core_config::public_key_t digest {};
      unsigned int length = 0;
      if (EVP_DigestFinal_ex(ctx.get(), digest.data(), &length) != 1 || length != digest.size()) return std::nullopt;
      return digest;
    }

    // Keep Windows sharing restrictions in force from verification until the
    // process stops, including later loads of the driver and DLLs.
    struct runtime_files_t {
      HANDLE directory = INVALID_HANDLE_VALUE;
      HANDLE config_parent = INVALID_HANDLE_VALUE;
      HANDLE config_directory = INVALID_HANDLE_VALUE;
      HANDLE config = nullptr;
      HANDLE credentials = nullptr;
      std::array<HANDLE, runtime_components.size()> files {};
  #ifdef SUNSHINE_BUNDLED_STRICT_EASYTIER
      std::vector<HANDLE> ancestors;
  #endif

      ~runtime_files_t() {
        for (const auto handle : files) {
          if (handle && handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
        }
        if (directory != INVALID_HANDLE_VALUE) CloseHandle(directory);
        if (config) CloseHandle(config);
        if (credentials) CloseHandle(credentials);
        if (config_directory != INVALID_HANDLE_VALUE) CloseHandle(config_directory);
        if (config_parent != INVALID_HANDLE_VALUE) CloseHandle(config_parent);
  #ifdef SUNSHINE_BUNDLED_STRICT_EASYTIER
        for (const auto handle : ancestors) CloseHandle(handle);
  #endif
      }
    };

    HANDLE
    lock_directory(const fs::path &path, DWORD access = FILE_READ_ATTRIBUTES) {
      const auto directory = CreateFileW(path.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                         FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
      if (directory != INVALID_HANDLE_VALUE && !plain_file_or_directory(directory, true)) {
        CloseHandle(directory);
        return INVALID_HANDLE_VALUE;
      }
      return directory;
    }

  #ifdef SUNSHINE_BUNDLED_STRICT_EASYTIER
    // The signed-in user may extract a portable package into a writable folder.
    // Pinning the named files alone would leave arbitrary sibling DLLs writable.
    bool
    runtime_directory_protected(HANDLE directory) {
      PSECURITY_DESCRIPTOR descriptor = nullptr;
      PSID owner = nullptr;
      PACL acl = nullptr;
      const auto result = GetSecurityInfo(directory, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                                          &owner, nullptr, &acl, nullptr, &descriptor);
      std::unique_ptr<void, decltype(&LocalFree)> security(descriptor, LocalFree);
      if (result != ERROR_SUCCESS || !owner || !acl) return false;

      PSID installer = nullptr;
      if (!ConvertStringSidToSidW(L"S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464", &installer)) return false;
      std::unique_ptr<void, decltype(&LocalFree)> installer_sid(installer, LocalFree);
      const auto trusted = [installer](PSID sid) {
        return IsWellKnownSid(sid, WinLocalSystemSid) || IsWellKnownSid(sid, WinBuiltinAdministratorsSid) || EqualSid(sid, installer);
      };
      if (!trusted(owner)) return false;

      constexpr DWORD mutation = FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY | FILE_WRITE_EA | FILE_WRITE_ATTRIBUTES |
                                 FILE_DELETE_CHILD | DELETE | WRITE_DAC | WRITE_OWNER | GENERIC_WRITE | GENERIC_ALL;
      for (DWORD index = 0; index < acl->AceCount; ++index) {
        void *entry = nullptr;
        if (!GetAce(acl, index, &entry)) return false;
        const auto &header = *static_cast<ACE_HEADER *>(entry);
        if ((header.AceFlags & INHERIT_ONLY_ACE) || header.AceType == ACCESS_DENIED_ACE_TYPE) continue;
        if (header.AceType != ACCESS_ALLOWED_ACE_TYPE) return false;
        auto &allow = *static_cast<ACCESS_ALLOWED_ACE *>(entry);
        if ((allow.Mask & mutation) && !trusted(&allow.SidStart)) return false;
      }
      return true;
    }

    bool
    only_bundled_components(const fs::path &directory) {
      // An earlier portable extraction may have left files behind before the
      // directory was protected. Keep all unpinned files out of the core's DLL search path.
      std::error_code error;
      fs::directory_iterator entry(directory, error);
      for (; !error && entry != fs::directory_iterator(); entry.increment(error)) {
        const auto name = entry->path().filename().native();
        if (std::find(runtime_components.begin(), runtime_components.end(), name) == runtime_components.end()) return false;
      }
      return !error;
    }
  #endif

    std::unique_ptr<runtime_files_t>
    verify_core(const fs::path &executable) {
      constexpr std::size_t hex_digest_size = 64;
      if (runtime_digests.size() != runtime_components.size() * hex_digest_size) return {};
      auto locked = std::make_unique<runtime_files_t>();
      const auto dir = executable.parent_path();
  #ifdef SUNSHINE_BUNDLED_STRICT_EASYTIER
      // Keep every path component above the application directory from being
      // replaced through an ancestor while Windows resolves the child path.
      std::vector<fs::path> parents;
      for (auto parent = dir.parent_path(); parent != parent.root_path(); parent = parent.parent_path()) {
        parents.push_back(parent);
      }
      locked->ancestors.reserve(parents.size());
      for (auto parent = parents.rbegin(); parent != parents.rend(); ++parent) {
        const auto handle = lock_directory(*parent);
        if (handle == INVALID_HANDLE_VALUE) return {};
        locked->ancestors.push_back(handle);
      }
      locked->directory = lock_directory(dir, FILE_READ_ATTRIBUTES | READ_CONTROL);
      if (locked->directory == INVALID_HANDLE_VALUE || !runtime_directory_protected(locked->directory) || !only_bundled_components(dir)) return {};
  #else
      locked->directory = lock_directory(dir);
      if (locked->directory == INVALID_HANDLE_VALUE) return {};
  #endif

      for (std::size_t index = 0; index < runtime_components.size(); ++index) {
        const auto path = dir / runtime_components[index];
        auto &file = locked->files[index];
        file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (file == INVALID_HANDLE_VALUE || !plain_file_or_directory(file, false)) return {};
        const auto digest = file_digest(file);
        if (!digest || core_config::key_hex(*digest) != runtime_digests.substr(index * hex_digest_size, hex_digest_size)) return {};
      }
      return locked;
    }

    // The environment the core runs with. Inherited ET_* overrides could
    // change the peer, RPC or security settings, so none is passed on.
    boost::process::v1::environment
    core_environment() {
      boost::process::v1::environment environment = boost::this_process::environment();
      std::vector<std::string> excluded_variables;
      for (const auto &entry : environment) {
        const auto name = entry.get_name();
        if (boost::istarts_with(name, "ET_") || boost::iequals(name, "PATH") ||
            boost::istarts_with(name, "SUNSHINE_SERVICE_EASYTIER_")) excluded_variables.push_back(name);
      }
      for (const auto &name : excluded_variables) environment.erase(name);
      return environment;
    }

    std::optional<std::string>
    render_runtime_config(const enrollment_t &enrollment, const host_key::key_pair_t &host_key,
                          const std::vector<std::string> &authorized_client_keys, const std::string &hostname,
                          const std::string &device_name, const std::wstring &reload_event) {
      const auto credential_file = credential_path();
      // The core takes a path with forward slashes.
      auto credential_text = file_handler::path_to_utf8(credential_file);
      std::replace(credential_text.begin(), credential_text.end(), '\\', '/');

      core_config::config_t config;
      config.hostname = hostname;
      config.virtual_ip = enrollment.virtual_ip;
      config.tcp_ports.push_back(std::to_string(net::map_port(nvhttp::PORT_HTTPS)));
      config.tcp_ports.push_back(std::to_string(net::map_port(nvhttp::PORT_HTTP)));
      config.tcp_ports.push_back(std::to_string(net::map_port(rtsp_stream::RTSP_SETUP_PORT)));
      config.udp_ports.push_back(std::to_string(net::map_port(stream::VIDEO_STREAM_PORT)));
      config.udp_ports.push_back(std::to_string(net::map_port(stream::CONTROL_PORT)));
      config.udp_ports.push_back(std::to_string(net::map_port(stream::AUDIO_STREAM_PORT)));
      config.udp_ports.push_back(std::to_string(net::map_port(stream::MIC_STREAM_PORT)));
      config.network_name = enrollment.network_name;
      config.network_secret = enrollment.network_secret;
      config.discovery_peers = enrollment.discovery_peers;
      config.latency_first = enrollment.latency_first;
      config.host_private_key = file_mapping::base64::encode(host_key.private_key.data(), host_key.private_key.size());
      config.host_public_key = file_mapping::base64::encode(host_key.public_key.data(), host_key.public_key.size());
      config.credential_file = std::move(credential_text);
      config.credential_reload_event.assign(reload_event.begin(), reload_event.end());
      config.device_name = device_name;

      return core_config::render_config(config, authorized_client_keys);
    }

    bool
    write_config(std::string_view configuration, std::string_view credentials, runtime_files_t &locked) {
      locked.config_parent = lock_directory(state_directory().parent_path());
      if (locked.config_parent == INVALID_HANDLE_VALUE) return false;
      locked.config_directory = lock_directory(state_directory());
      if (locked.config_directory == INVALID_HANDLE_VALUE) return false;
      locked.credentials = protected_file::store_locked(credential_path(), credentials);
      if (!locked.credentials) return false;
      locked.config = protected_file::store_locked(config_path(), configuration);
      return locked.config != nullptr;
    }

    std::wstring
    service_job_name() {
  #ifdef SUNSHINE_BUNDLED_STRICT_EASYTIER
      std::array<wchar_t, 128> name {};
      const auto length = GetEnvironmentVariableW(windows_service_job::environment_name, name.data(), static_cast<DWORD>(name.size()));
      if (length && length < name.size()) {
        std::wstring result(name.data(), length);
        if (result.starts_with(windows_service_job::name_prefix)) return result;
      }
  #endif
      return {};
    }

    using windows_service_job::handle_t;

    handle_t
    create_named_event(const std::wstring &name, BOOL manual_reset) {
      PSECURITY_DESCRIPTOR descriptor = nullptr;
      if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;RC;;;OW)", SDDL_REVISION_1, &descriptor, nullptr)) {
        return {nullptr, CloseHandle};
      }
      std::unique_ptr<void, decltype(&LocalFree)> security(descriptor, LocalFree);
      SECURITY_ATTRIBUTES attributes {sizeof(attributes), descriptor, FALSE};
      SetLastError(ERROR_SUCCESS);
      handle_t event(CreateEventW(&attributes, manual_reset, FALSE, name.c_str()), CloseHandle);
      if (GetLastError() == ERROR_ALREADY_EXISTS) event.reset();
      return event;
    }

    std::string
    read_runtime_file(const fs::path &path) {
      const auto file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
      if (file == INVALID_HANDLE_VALUE) return {};
      handle_t handle(file, CloseHandle);
      LARGE_INTEGER size {};
      if (!plain_file_or_directory(file, false) || !GetFileSizeEx(file, &size) ||
          size.QuadPart <= 0 || size.QuadPart > 2 * 1024 * 1024) return {};
      std::string contents(static_cast<std::size_t>(size.QuadPart), '\0');
      DWORD read = 0;
      if (!ReadFile(file, contents.data(), static_cast<DWORD>(contents.size()), &read, nullptr) || read != contents.size()) return {};
      return contents;
    }

    bool
    runtime_configuration_matches(std::string_view configuration, const std::vector<std::string> &keys, bool live_reload) {
      const auto startup = read_runtime_file(config_path());
      if (startup != configuration && (!live_reload || !core_config::matches_after_key_update(startup, configuration))) return false;
      auto current = nlohmann::json::parse(read_runtime_file(credential_path()), nullptr, false);
      const auto expected = core_config::render_credentials(keys, 0);
      if (!current.is_object() || !expected) return false;
      for (auto &entry : current) {
        if (!entry.is_object() || !entry.contains("created_at_unix") || !entry["created_at_unix"].is_number_integer()) return false;
        entry["created_at_unix"] = 0;
      }
      return current == nlohmann::json::parse(*expected, nullptr, false);
    }

    bool
    pin_for_process(const runtime_files_t &files, HANDLE job, HANDLE process) {
      const auto pin = [process](HANDLE file) {
        HANDLE duplicate = nullptr;
        return DuplicateHandle(GetCurrentProcess(), file, process, &duplicate, 0, FALSE, DUPLICATE_SAME_ACCESS) != FALSE;
      };
      if (!pin(files.directory) || !pin(files.config_parent) || !pin(files.config_directory) || !pin(files.config) ||
          !std::all_of(files.files.begin(), files.files.end(), pin)) return false;
  #ifdef SUNSHINE_BUNDLED_STRICT_EASYTIER
      if (!std::all_of(files.ancestors.begin(), files.ancestors.end(), pin)) return false;
  #endif
      // Keep the named inner job open until its core exits so the next host can find it.
      HANDLE keep_job = nullptr;
      return DuplicateHandle(GetCurrentProcess(), job, process, &keep_job, JOB_OBJECT_QUERY, FALSE, 0) != FALSE;
    }

    handle_t
    open_runtime_job(const std::wstring &name) {
      return {OpenJobObjectW(JOB_OBJECT_QUERY | JOB_OBJECT_TERMINATE, FALSE, name.c_str()), CloseHandle};
    }

    handle_t
    find_runtime_process(HANDLE job, const fs::path &executable) {
      struct {
        DWORD assigned;
        DWORD count;
        ULONG_PTR pids[16];
      } list {};
      if (!QueryInformationJobObject(job, JobObjectBasicProcessIdList, &list, sizeof(list), nullptr) ||
          list.count > std::size(list.pids)) return {nullptr, CloseHandle};

      handle_t found(nullptr, CloseHandle);
      const auto expected = executable.native();
      for (DWORD index = 0; index < list.count; ++index) {
        const auto pid = static_cast<DWORD>(list.pids[index]);
        handle_t process(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid), CloseHandle);
        if (!process) continue;
        BOOL member = FALSE;
        DWORD session = 0;
        if (!IsProcessInJob(process.get(), job, &member) || !member || !ProcessIdToSessionId(pid, &session) ||
            session != 0 || WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT) continue;
        std::wstring path(expected.size() + 1, L'\0');
        DWORD length = static_cast<DWORD>(path.size());
        if (!QueryFullProcessImageNameW(process.get(), 0, path.data(), &length)) continue;
        path.resize(length);
        if (CompareStringOrdinal(path.c_str(), -1, expected.c_str(), -1, TRUE) != CSTR_EQUAL) continue;
        if (found) return {nullptr, CloseHandle};
        found = std::move(process);
      }
      return found;
    }
#else
    fs::path
    find_core() {
      return {};
    }
#endif
  }  // namespace

  std::filesystem::path
  state_directory() {
    return platf::appdata() / "remote_connect";
  }

  static bool
  virtual_subnet_conflicts_except(const std::string &virtual_ip, std::wstring_view own_adapter) {
#ifdef _WIN32
    boost::system::error_code parse_error;
    const auto address = boost::asio::ip::make_address_v4(virtual_ip, parse_error);
    if (parse_error) return true;

    constexpr std::uint32_t target_mask = 0xffffff00u;
    const auto target_start = address.to_uint() & target_mask;
    const auto target_end = target_start | ~target_mask;

    ULONG size = 16 * 1024;
    std::vector<unsigned char> buffer(size);
    auto adapters = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buffer.data());
    auto result = GetAdaptersAddresses(
      AF_INET,
      GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
      nullptr,
      adapters,
      &size
    );
    if (result == ERROR_BUFFER_OVERFLOW) {
      buffer.resize(size);
      adapters = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buffer.data());
      result = GetAdaptersAddresses(
        AF_INET,
        GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
        nullptr,
        adapters,
        &size
      );
    }
    if (result != NO_ERROR) return true;

    bool found_own_address = own_adapter.empty();
    for (auto adapter = adapters; adapter; adapter = adapter->Next) {
      if (adapter->OperStatus != IfOperStatusUp) continue;
      for (auto unicast = adapter->FirstUnicastAddress; unicast; unicast = unicast->Next) {
        if (!unicast->Address.lpSockaddr || unicast->Address.lpSockaddr->sa_family != AF_INET ||
            unicast->OnLinkPrefixLength > 32) {
          continue;
        }
        const auto sockaddr = reinterpret_cast<const sockaddr_in *>(unicast->Address.lpSockaddr);
        const auto local = ntohl(sockaddr->sin_addr.s_addr);
        const auto prefix = static_cast<unsigned int>(unicast->OnLinkPrefixLength);
        if (!own_adapter.empty() && adapter->FriendlyName && own_adapter == adapter->FriendlyName &&
            local == address.to_uint() && prefix == 24) {
          found_own_address = true;
          continue;
        }
        const auto mask = prefix == 0 ? 0u : 0xffffffffu << (32 - prefix);
        const auto local_start = local & mask;
        const auto local_end = local_start | ~mask;
        if (target_start <= local_end && local_start <= target_end) return true;
      }
    }
    // An inherited core may not have finished configuring its adapter.
    return !found_own_address;
#else
    (void) virtual_ip;
    (void) own_adapter;
    return false;
#endif
  }

  bool
  virtual_subnet_conflicts(const std::string &virtual_ip) {
    return virtual_subnet_conflicts_except(virtual_ip, {});
  }

  peer_probe_result_t
  probe_peer(std::string peer) {
    const auto normalized_peer = normalize_peer_url(peer);
    if (!normalized_peer) {
      return { false, "invalid_peer" };
    }
#ifndef _WIN32
    (void) normalized_peer;
    return { false, "runtime_unavailable" };
#else
    static std::mutex probe_mutex;
    const std::unique_lock probe_lock(probe_mutex, std::try_to_lock);
    if (!probe_lock.owns_lock()) {
      return { false, "probe_failed" };
    }

    const auto executable = find_core();
    const auto verified_files = executable.empty() ? nullptr : verify_core(executable);
    if (!verified_files) {
      return { false, "runtime_unavailable" };
    }

    const auto key_pair = host_key::generate();
    const auto rpc_port = available_rpc_port();
    if (!key_pair || !rpc_port) {
      return { false, "probe_failed" };
    }

    const auto probe_id = uuid_util::uuid_t::generate().string();
    const auto base_directory = state_directory();
    if (!protected_file::ensure_directory(base_directory)) {
      return { false, "probe_failed" };
    }
    const auto directory = base_directory / ("probe-" + probe_id);
    std::error_code filesystem_error;
    if (!std::filesystem::create_directory(directory, filesystem_error) || filesystem_error) {
      return { false, "probe_failed" };
    }
    const auto cleanup = util::fail_guard([&] {
      std::error_code ignored;
      std::filesystem::remove_all(directory, ignored);
    });

    const auto config_path = directory / "probe.toml";
    const auto key_base64 = [](const auto &key) {
      return file_mapping::base64::encode(key.data(), key.size());
    };
    auto credential_file = file_handler::path_to_utf8(directory / "credentials.json");
    std::replace(credential_file.begin(), credential_file.end(), '\\', '/');
    core_config::config_t config {
      .hostname = "Sunshine secure-mode probe",
      .virtual_ip = "100.127.0.1",
      .network_name = "sunshine-probe-" + probe_id,
      .network_secret = "sunshine-probe-secret-" + probe_id,
      .discovery_peers = { *normalized_peer },
      .latency_first = false,
      .host_private_key = key_base64(key_pair->private_key),
      .host_public_key = key_base64(key_pair->public_key),
      .credential_file = std::move(credential_file),
    };
    const auto config_text = core_config::render_config(config, {});
    const auto credential_text = core_config::render_credentials({}, static_cast<std::int64_t>(std::time(nullptr)));
    if (!config_text || !credential_text || !protected_file::store(config_path, *config_text) ||
        !protected_file::store(directory / "credentials.json", *credential_text)) {
      return { false, "probe_failed" };
    }

    namespace bp = boost::process::v1;
    const auto environment = core_environment();
    const boost::filesystem::path working_dir(executable.parent_path().native());
    std::error_code launch_error;
    bp::group process_group;
    bp::pipe output;
    bp::child process(
      bp::exe = executable.native(),
      bp::args = std::vector<std::wstring> {
        L"--config-file", config_path.native(),
        L"--no-tun", L"--no-listener", L"--disable-env-parsing",
        L"--disable-udp-hole-punching", L"--disable-tcp-hole-punching",
        L"--stun-servers", L"--stun-servers-v6",
        L"--rpc-portal", L"127.0.0.1:" + std::to_wstring(*rpc_port),
        L"--rpc-portal-whitelist", L"192.0.2.0/24",
        L"--console-log-level", L"warn", L"--file-log-level", L"off",
      },
      process_group,
      environment,
      bp::start_dir(working_dir),
      bp::windows::create_no_window,
      bp::std_in < bp::null,
      (bp::std_out & bp::std_err) > output,
      launch_error);
    if (launch_error || !process.valid()) {
      return { false, "probe_failed" };
    }
    const auto stop = util::fail_guard([&] {
      std::error_code ignored;
      if (process.running(ignored)) {
        process.terminate(ignored);
      }
      WaitForSingleObject(process.native_handle(), 1000);
    });

    // EasyTier's rolling file logger buffers writes. Read the connection
    // result from the live console instead, without recording probe output.
    const auto deadline = std::chrono::steady_clock::now() + 6s;
    constexpr auto reconnect_event = "::connectivity::manual: manual reconnect task done "sv;
    constexpr auto reconnect_result = " reconnect_result="sv;
    std::array<char, 4096> buffer;
    std::string pending;
    bool handshake_closed = false;
    while (std::chrono::steady_clock::now() < deadline) {
      DWORD available = 0;
      if (PeekNamedPipe(output.native_source(), nullptr, 0, nullptr, &available, nullptr) && available) {
        const auto read = output.read(buffer.data(), std::min<std::size_t>(available, buffer.size()));
        if (read == 0) {
          return { false, "probe_failed" };
        }
        pending.append(buffer.data(), read);
        std::size_t begin = 0;
        for (auto newline = pending.find('\n'); newline != std::string::npos; newline = pending.find('\n', begin)) {
          const auto line = std::string_view(pending).substr(begin, newline - begin);
          begin = newline + 1;
          const auto event = line.find(reconnect_event);
          if (event == std::string_view::npos) {
            continue;
          }
          const auto field = line.find(reconnect_result, event + reconnect_event.size());
          if (field == std::string_view::npos) {
            continue;
          }
          const auto result = line.substr(field + reconnect_result.size());
          if (result == "Ok(())"sv || result == "Ok(())\r"sv) {
            return { true, "success" };
          }
          handshake_closed |= result.starts_with("Err(wait response error: conn closed during wait handshake response"sv);
        }
        pending.erase(0, begin);
        if (pending.size() > buffer.size()) {
          pending.clear();
        }
        continue;
      }
      std::error_code status_error;
      if (!process.running(status_error) || status_error) {
        return { false, "probe_failed" };
      }
      std::this_thread::sleep_for(50ms);
    }

    return { false, handshake_closed ? "handshake_closed" : "unreachable" };
#endif
  }

  struct runtime_t::state_t {
#ifdef _WIN32
    const std::wstring service_job = service_job_name();
    std::unique_ptr<runtime_files_t> verified_files;
    handle_t job {nullptr, CloseHandle};
    handle_t process {nullptr, CloseHandle};
    handle_t credential_reload_event {nullptr, CloseHandle};
    handle_t credential_applied_event {nullptr, CloseHandle};
    std::chrono::steady_clock::time_point observed_since;
    bool exit_logged = false;
    bool rollback_pending = false;
#endif
  };

  runtime_t::runtime_t():
      state_(std::make_unique<state_t>()) {
  }

  runtime_t::~runtime_t() {
    release();
  }

  bool
  runtime_t::available() const {
    return !find_core().empty();
  }

  process_state_e
  runtime_t::process_state(std::string &error) {
#ifdef _WIN32
    if (!state_->process || state_->rollback_pending) return process_state_e::stopped;
    const auto process = state_->process.get();
    const auto result = WaitForSingleObject(process, 0);
    if (result == WAIT_TIMEOUT) return process_state_e::running;
    if (result != WAIT_OBJECT_0) {
      error = "Unable to query EasyTier process state: " +
              std::error_code(static_cast<int>(GetLastError()), std::system_category()).message();
      return process_state_e::unknown;
    }

    DWORD exit_code;
    error = "EasyTier core exited unexpectedly (PID " + std::to_string(GetProcessId(process));
    if (GetExitCodeProcess(process, &exit_code)) {
      error += ", exit code " + std::to_string(exit_code);
    } else {
      error += ", exit code unavailable: " + std::error_code(static_cast<int>(GetLastError()), std::system_category()).message();
    }
    error += ')';
    if (!state_->exit_logged) {
      state_->exit_logged = true;
      FILETIME created, exited, kernel, user;
      const auto ticks = [](const FILETIME &time) {
        return (static_cast<std::uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
      };
      if (GetProcessTimes(process, &created, &exited, &kernel, &user) && ticks(exited) >= ticks(created)) {
        BOOST_LOG(warning) << error << "; process ran for " << (ticks(exited) - ticks(created)) / 10000 << " ms";
      } else {
        const auto elapsed = std::chrono::steady_clock::now() - state_->observed_since;
        BOOST_LOG(warning) << error << "; detected " <<
          std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count() << " ms after monitoring began";
      }
    }
    return process_state_e::exited;
#else
    (void) error;
    return process_state_e::stopped;
#endif
  }

  bool
  runtime_t::start(
    const enrollment_t &enrollment,
    const host_key::key_pair_t &host_key,
    const std::vector<std::string> &authorized_client_keys,
    const std::string &hostname,
    std::string &error
  ) {
#ifndef _WIN32
    (void) enrollment;
    (void) host_key;
    (void) authorized_client_keys;
    (void) hostname;
    error = installation_required_error;
    return false;
#else
    if (running(error)) return true;
    error.clear();
    const auto executable = find_core();
    const auto device_name = state_->service_job.empty() ? std::string {} :
                             "Sunshine-ET-" + core_config::key_hex(host_key.public_key).substr(0, 16);
    const auto event_name = credential_reload_event_name(state_->service_job);
    const auto applied_name = event_name + L"-applied";
    const auto configuration = render_runtime_config(enrollment, host_key, authorized_client_keys, hostname, device_name, event_name);
    const auto credentials = core_config::render_credentials(authorized_client_keys, static_cast<std::int64_t>(std::time(nullptr)));
    handle_t parent(nullptr, CloseHandle);
    std::wstring job_name;
    if (!state_->service_job.empty()) {
      parent.reset(OpenJobObjectW(JOB_OBJECT_ALL_ACCESS, FALSE, state_->service_job.c_str()));
      if (!parent) {
        error = "Unable to open the service's EasyTier job";
        return false;
      }
      job_name = state_->service_job + L"-core";
      if (!state_->job) state_->job = open_runtime_job(job_name);
      if (state_->job && !executable.empty() && configuration && credentials) {
        auto running = find_runtime_process(state_->job.get(), executable);
        auto verified = running ? verify_core(executable) : nullptr;
        handle_t reload(OpenEventW(EVENT_MODIFY_STATE, FALSE, event_name.c_str()), CloseHandle);
        const bool missing_request = !reload && GetLastError() == ERROR_FILE_NOT_FOUND;
        handle_t applied(OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, applied_name.c_str()), CloseHandle);
        // Legacy cores hold neither event. They can only be adopted with an
        // exact match of both files, including the startup key list.
        const bool legacy = missing_request && !applied && GetLastError() == ERROR_FILE_NOT_FOUND;
        // The service core holds both events across Sunshine sessions. An unset
        // acknowledgement means the previous host may have stopped mid-update.
        const bool ready = reload && applied && WaitForSingleObject(applied.get(), 0) == WAIT_OBJECT_0;
        if (verified && (ready || legacy)) {
          // Unlike the immutable TOML, this lock belongs to the host so it can
          // replace the file on the next permission change.
          const auto file = CreateFileW(credential_path().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
          if (file != INVALID_HANDLE_VALUE) verified->credentials = file;
        }
        if (verified && verified->credentials && runtime_configuration_matches(*configuration, authorized_client_keys, ready) &&
            !virtual_subnet_conflicts_except(enrollment.virtual_ip, std::wstring(device_name.begin(), device_name.end())) &&
            WaitForSingleObject(running.get(), 0) == WAIT_TIMEOUT) {
          state_->process = std::move(running);
          state_->verified_files = std::move(verified);
          state_->credential_reload_event = std::move(reload);
          state_->credential_applied_event = std::move(applied);
          state_->observed_since = std::chrono::steady_clock::now();
          state_->exit_logged = false;
          BOOST_LOG(info) << "Continuing with the service's EasyTier core (PID " << GetProcessId(state_->process.get()) << ')';
          return true;
        }
      }
    }

    if (!stop()) {
      error = "Unable to confirm the previous EasyTier process stopped";
      return false;
    }
    if (executable.empty()) {
      error = installation_required_error;
      return false;
    }
    if (!configuration || !credentials) {
      error = "Unable to render the authorized EasyTier configuration";
      return false;
    }
    if (virtual_subnet_conflicts(enrollment.virtual_ip)) {
      error = "The remote virtual subnet overlaps an active local network. Reset remote access to choose a safe address.";
      return false;
    }

    const auto executable_utf8 = file_handler::path_to_utf8(executable);
    const auto config_utf8 = file_handler::path_to_utf8(config_path());
    // The core's CLI splits this option at commas even inside an argv value.
    if (config_utf8.find(',') != std::string::npos) {
      error = "The EasyTier configuration path contains a comma";
      return false;
    }
    auto environment = core_environment();
    boost::filesystem::path working_dir(executable.parent_path().native());

    auto verified_files = verify_core(executable);
    if (!verified_files) {
      error = runtime_mismatch_error;
      return false;
    }

    const auto rpc_port = available_rpc_port();
    if (!rpc_port) {
      error = "Unable to select a loopback EasyTier management port";
      return false;
    }

    handle_t job = parent ? windows_service_job::create_private_job(job_name) :
                            handle_t(CreateJobObjectW(nullptr, nullptr), CloseHandle);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits {};
    // Standalone Sunshine owns the runtime job. Under the service, its
    // parent job owns the process lifetime across capture-session changes.
    if (!parent) limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || (!parent && !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)))) {
      error = "Unable to configure the EasyTier process job: " +
              std::error_code(static_cast<int>(GetLastError()), std::system_category()).message();
      return false;
    }

    auto reload_event = create_named_event(event_name, FALSE);
    auto applied_event = create_named_event(applied_name, TRUE);
    if (!reload_event || !applied_event) {
      error = "Unable to create the EasyTier credential reload event";
      return false;
    }
    if (!write_config(*configuration, *credentials, *verified_files)) {
      error = "Unable to write or protect the EasyTier configuration";
      return false;
    }

    // EasyTier translates port zero to its fixed discovery range before
    // binding. Select a concrete loopback port and deny loopback RPC clients.
    const std::string command = "\"" + executable_utf8 + "\" --config-file \"" + config_utf8 +
                                "\" --rpc-portal 127.0.0.1:" + std::to_string(*rpc_port) +
                                " --rpc-portal-whitelist 192.0.2.0/24"
                                " --disable-env-parsing --console-log-level off --file-log-level off";
    std::error_code error_code;
    // The service job is only available to the verified bundled runtime.
    const auto token_source = parent ? platf::elevated_command_token_e::system_session :
                                       platf::elevated_command_token_e::user_session;
    const auto child = platf::create_suspended_elevated_process_in_job(
      executable, command, working_dir, environment, error_code, job.get(), token_source, parent.get());
    handle_t thread(child.thread, CloseHandle);
    if (!child.process) {
      error = error_code ? error_code.message() : "Unable to start EasyTier core";
      return false;
    }

    // Retain the handles and file locks until stop() confirms rollback.
    state_->process.reset(child.process);
    state_->job = std::move(job);
    state_->verified_files = std::move(verified_files);
    state_->credential_reload_event = std::move(reload_event);
    state_->credential_applied_event = std::move(applied_event);
    if (error_code) {
      error = error_code.message();
    } else if (parent && !pin_for_process(*state_->verified_files, state_->job.get(), child.process)) {
      error = "Unable to retain the verified EasyTier process resources";
    } else if (!thread || ResumeThread(thread.get()) == static_cast<DWORD>(-1)) {
      error = "Unable to resume the EasyTier process";
    }
    if (!error.empty()) {
      state_->rollback_pending = true;
      if (!stop()) error += "; unable to confirm EasyTier process exit";
      return false;
    }
    state_->observed_since = std::chrono::steady_clock::now();
    state_->exit_logged = false;
    BOOST_LOG(info) << "EasyTier core launched (PID " << GetProcessId(child.process) << ')';
    return true;
#endif
  }

  bool
  runtime_t::update_authorized_keys(const std::vector<std::string> &authorized_client_keys, std::string &error) {
#ifndef _WIN32
    (void) authorized_client_keys;
    error = installation_required_error;
    return false;
#else
    error.clear();
    if (!state_->process || !state_->verified_files || state_->rollback_pending) {
      error = "EasyTier is not running";
      return false;
    }
    if (WaitForSingleObject(state_->process.get(), 0) != WAIT_TIMEOUT) {
      error = "EasyTier exited while updating its credentials";
      return false;
    }
    if (!state_->credential_reload_event || !state_->credential_applied_event ||
        WaitForSingleObject(state_->credential_applied_event.get(), 0) != WAIT_OBJECT_0) {
      error = "EasyTier credential reload is unavailable";
      return false;
    }
    const auto credentials = core_config::render_credentials(
      authorized_client_keys, static_cast<std::int64_t>(std::time(nullptr)));
    if (!credentials) {
      error = "Unable to render the authorized EasyTier credentials";
      return false;
    }

    if (!ResetEvent(state_->credential_applied_event.get())) {
      error = "Unable to begin the EasyTier credential reload";
      return false;
    }
    if (state_->verified_files->credentials) {
      CloseHandle(state_->verified_files->credentials);
      state_->verified_files->credentials = nullptr;
    }
    const auto replacement = protected_file::store_locked(credential_path(), *credentials);
    if (!replacement) {
      error = "Unable to publish the updated EasyTier credentials";
      return false;
    }
    state_->verified_files->credentials = static_cast<HANDLE>(replacement);
    if (!SetEvent(state_->credential_reload_event.get())) {
      error = "Unable to notify EasyTier about the updated credentials";
      return false;
    }
    const HANDLE wait_for[] = {state_->process.get(), state_->credential_applied_event.get()};
    if (WaitForMultipleObjects(2, wait_for, FALSE, 2000) != WAIT_OBJECT_0 + 1) {
      // A late acknowledgement must never satisfy the next update.
      state_->credential_reload_event.reset();
      error = "EasyTier did not confirm the credential reload";
      return false;
    }
    return true;
#endif
  }

  bool
  runtime_t::stop() {
#ifdef _WIN32
    if (!state_->job && !state_->service_job.empty()) {
      state_->job = open_runtime_job(state_->service_job + L"-core");
      if (!state_->job && GetLastError() != ERROR_FILE_NOT_FOUND) return false;
    }
    if (state_->job) {
      JOBOBJECT_BASIC_ACCOUNTING_INFORMATION accounting {};
      if (!QueryInformationJobObject(state_->job.get(), JobObjectBasicAccountingInformation, &accounting, sizeof(accounting), nullptr)) return false;
      if (accounting.ActiveProcesses != 0 && !TerminateJobObject(state_->job.get(), 1)) return false;
      const auto deadline = GetTickCount64() + 5000;
      if (state_->process && WaitForSingleObject(state_->process.get(), 5000) != WAIT_OBJECT_0) return false;
      do {
        if (!QueryInformationJobObject(state_->job.get(), JobObjectBasicAccountingInformation, &accounting, sizeof(accounting), nullptr)) return false;
        if (accounting.ActiveProcesses == 0) break;
        Sleep(10);
      } while (GetTickCount64() < deadline);
      if (accounting.ActiveProcesses != 0) return false;
    }
    state_->process.reset();
    state_->job.reset();
    state_->verified_files.reset();
    state_->credential_reload_event.reset();
    state_->credential_applied_event.reset();
    state_->rollback_pending = false;
#endif
    return true;
  }

  void
  runtime_t::release() {
#ifdef _WIN32
    if (state_->service_job.empty() || state_->rollback_pending) {
      stop();
      return;
    }
    state_->process.reset();
    state_->job.reset();
    state_->verified_files.reset();
    state_->credential_reload_event.reset();
    state_->credential_applied_event.reset();
#endif
  }

}  // namespace remote_connect::easytier
