#include "easytier.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address_v4.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/process/v1.hpp>
#include <openssl/evp.h>

#ifdef _WIN32
  #include <winsock2.h>
  #include <iphlpapi.h>
  #include <windows.h>
  #include <aclapi.h>
  #include <sddl.h>
  #include <shlobj.h>
#endif

#include "core_config.h"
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

using namespace std::literals;

namespace remote_connect::easytier {
  namespace {
    namespace fs = std::filesystem;

#ifdef _WIN32
    fs::path
    config_path() {
      return platf::appdata() / "remote-connect.toml";
    }

    // The core's credential file: the authorized device keys, written from
    // what the caller passes, each time the core starts.
    fs::path
    credential_path() {
      return platf::appdata() / "remote-credentials.json";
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
      return platf::appdata().parent_path() / L"tools" / L"EasyTier-Strict";
  #else
      PWSTR program_files = nullptr;
      const auto result = SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &program_files);
      std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> folder(program_files, CoTaskMemFree);
      if (FAILED(result) || !folder) return {};

      return fs::path(folder.get()) / L"EasyTier-Strict";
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
        if (boost::istarts_with(name, "ET_") || boost::iequals(name, "PATH")) excluded_variables.push_back(name);
      }
      for (const auto &name : excluded_variables) environment.erase(name);
      return environment;
    }

    // `authorized_client_keys` is what the core will be told: the EasyTier
    // public keys of the devices the host authorizes, as lowercase hex. The
    // caller passes the set it wants in force; nothing is read from storage
    // here, so the files always say what the caller considers authorized.
    bool
    write_config(
      const enrollment_t &enrollment,
      const host_key::key_pair_t &host_key,
      const std::vector<std::string> &authorized_client_keys,
      const std::string &hostname,
      runtime_files_t &locked
    ) {
      // A malformed key would change what the credential file says, or break
      // it. Leaving the file out instead would quietly turn a host that means
      // to check device keys into one that does not, so the start fails.
      const auto credentials = core_config::render_credentials(
        authorized_client_keys,
        static_cast<std::int64_t>(std::time(nullptr))
      );
      if (!credentials) {
        BOOST_LOG(error) << "An authorized remote client key is not well-formed; refusing to start EasyTier with it";
        return false;
      }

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
      config.host_private_key = file_mapping::base64::encode(host_key.private_key.data(), host_key.private_key.size());
      config.host_public_key = file_mapping::base64::encode(host_key.public_key.data(), host_key.public_key.size());
      config.credential_file = std::move(credential_text);

      const auto rendered = core_config::render_config(config, authorized_client_keys);
      if (!rendered) return false;
      locked.config_directory = lock_directory(config_path().parent_path());
      if (locked.config_directory == INVALID_HANDLE_VALUE) return false;
      locked.credentials = protected_file::store_locked(credential_file, *credentials);
      if (!locked.credentials) return false;
      locked.config = protected_file::store_locked(config_path(), *rendered);
      return locked.config != nullptr;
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
    return platf::appdata();
  }

  bool
  virtual_subnet_conflicts(const std::string &virtual_ip) {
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
        const auto mask = prefix == 0 ? 0u : 0xffffffffu << (32 - prefix);
        const auto local_start = local & mask;
        const auto local_end = local_start | ~mask;
        if (target_start <= local_end && local_start <= target_end) return true;
      }
    }
#else
    (void) virtual_ip;
#endif
    return false;
  }

  struct runtime_t::state_t {
#ifdef _WIN32
    std::unique_ptr<runtime_files_t> verified_files;
    std::unique_ptr<void, decltype(&CloseHandle)> job {nullptr, CloseHandle};
    std::chrono::steady_clock::time_point started_at;
    bool exit_logged = false;
#endif
    std::optional<boost::process::v1::child> process;
  };

  runtime_t::runtime_t():
      state_(std::make_unique<state_t>()) {
  }

  runtime_t::~runtime_t() {
    stop();
  }

  bool
  runtime_t::available() const {
    return !find_core().empty();
  }

  bool
  runtime_t::bundled_available() const {
#ifdef SUNSHINE_BUNDLED_STRICT_EASYTIER
    return available();
#else
    return false;
#endif
  }

  process_state_e
  runtime_t::process_state(std::string &error) {
#ifdef _WIN32
    if (!state_->process) return process_state_e::stopped;
    if (!state_->process->valid()) {
      error = "Unable to query EasyTier process state";
      return process_state_e::unknown;
    }

    const auto process = state_->process->native_handle();
    const auto result = WaitForSingleObject(process, 0);
    if (result == WAIT_TIMEOUT) return process_state_e::running;
    if (result != WAIT_OBJECT_0) {
      error = "Unable to query EasyTier process state: " +
              std::error_code(static_cast<int>(GetLastError()), std::system_category()).message();
      return process_state_e::unknown;
    }

    DWORD exit_code;
    error = "EasyTier core exited unexpectedly (PID " + std::to_string(state_->process->id());
    if (GetExitCodeProcess(process, &exit_code)) {
      error += ", exit code " + std::to_string(exit_code);
    } else {
      error += ", exit code unavailable: " + std::error_code(static_cast<int>(GetLastError()), std::system_category()).message();
    }
    error += ')';
    if (!state_->exit_logged) {
      state_->exit_logged = true;
      const auto elapsed = std::chrono::steady_clock::now() - state_->started_at;
      BOOST_LOG(warning) << error << "; detected " <<
        std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count() << " ms after launch";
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
    if (!stop()) {
      error = "Unable to confirm the previous EasyTier process stopped";
      return false;
    }
    error.clear();

    if (virtual_subnet_conflicts(enrollment.virtual_ip)) {
      error = "The remote virtual subnet overlaps an active local network. Reset remote access to choose a safe address.";
      return false;
    }

    const auto executable = find_core();
    if (executable.empty()) {
      error = installation_required_error;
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

    std::unique_ptr<void, decltype(&CloseHandle)> job(CreateJobObjectW(nullptr, nullptr), CloseHandle);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits {};
    // The core and its descendants must die if Sunshine releases the last
    // handle, including if Sunshine crashes.
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
      error = "Unable to configure the EasyTier process job: " +
              std::error_code(static_cast<int>(GetLastError()), std::system_category()).message();
      return false;
    }

    if (!write_config(enrollment, host_key, authorized_client_keys, hostname, *verified_files)) {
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
  #ifdef SUNSHINE_BUNDLED_STRICT_EASYTIER
    // The verified bundled runtime is a background network component. Let it
    // start with the service before an interactive user signs in.
    constexpr auto token_source = platf::elevated_command_token_e::current_process;
  #else
    constexpr auto token_source = platf::elevated_command_token_e::user_session;
  #endif
    auto child = platf::run_elevated_command_in_job(executable, command, working_dir, environment, error_code, job.get(), token_source);
    if (error_code || !child.valid()) {
      error = error_code ? error_code.message() : "Unable to start EasyTier core";
      return false;
    }

    state_->process.emplace(std::move(child));
    state_->started_at = std::chrono::steady_clock::now();
    state_->exit_logged = false;
    state_->job = std::move(job);
    state_->verified_files = std::move(verified_files);
    return true;
#endif
  }

  bool
  runtime_t::stop() {
#ifdef _WIN32
    if (state_->process && !state_->process->valid()) return false;
    if (state_->process && state_->process->valid()) {
      if (!state_->job) return false;
      const auto process = state_->process->native_handle();
      const auto job = state_->job.get();
      JOBOBJECT_BASIC_ACCOUNTING_INFORMATION accounting {};
      if (!QueryInformationJobObject(job, JobObjectBasicAccountingInformation, &accounting, sizeof(accounting), nullptr)) return false;
      if (accounting.ActiveProcesses != 0 && !TerminateJobObject(job, 1)) return false;
      auto result = WaitForSingleObject(process, 0);
      if (result == WAIT_TIMEOUT) {
        result = WaitForSingleObject(process, 5000);
      }
      if (result != WAIT_OBJECT_0) return false;
      if (!QueryInformationJobObject(job, JobObjectBasicAccountingInformation, &accounting, sizeof(accounting), nullptr) ||
          accounting.ActiveProcesses != 0) return false;
    }
#endif
    state_->process.reset();
#ifdef _WIN32
    state_->job.reset();
    state_->verified_files.reset();
#endif
    return true;
  }

}  // namespace remote_connect::easytier
