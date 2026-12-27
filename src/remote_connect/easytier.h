#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "core_config.h"
#include "host_key.h"
#include "types.h"

namespace remote_connect::easytier {

  enum class process_state_e { stopped, running, exited, unknown };

  inline constexpr char installation_required_error[] =
    "Strict remote access needs the verified EasyTier runtime for this Sunshine build.";

  inline constexpr char runtime_mismatch_error[] =
    "EasyTier failed the strict runtime integrity check. Remote access stays off.";

  // The remote_connect subdirectory of Sunshine's application data directory.
  std::filesystem::path
  state_directory();

  bool
  virtual_subnet_conflicts(const std::string &virtual_ip);

  struct peer_probe_result_t {
    bool secure_mode_supported = false;
    std::string code;
  };

  // Starts a short-lived, secure-mode EasyTier instance without a listener or
  // virtual network interface and checks the supplied discovery peer. The
  // result only tells whether that peer completed a secure-mode handshake
  // with the temporary probe identity. It is not a connectivity check for
  // the active runtime, which uses another network identity and device keys.
  // The probe never changes the active remote-connection runtime or settings.
  peer_probe_result_t
  probe_peer(std::string peer);

  class runtime_t {
  public:
    runtime_t();
    ~runtime_t();

    runtime_t(const runtime_t &) = delete;
    runtime_t &
    operator=(const runtime_t &) = delete;

    bool
    available() const;

    process_state_e
    process_state(std::string &error);

    bool
    running(std::string &error) {
      return process_state(error) == process_state_e::running;
    }

    // Starts the core in secure mode, showing `host_key` to devices, with
    // `authorized_client_keys` in force: the EasyTier public keys of the
    // devices this host authorizes, as lowercase hex. An empty set authorizes
    // no device. The set is passed in on every start, so the files the core
    // reads always say what the caller currently considers authorized.
    //
    // A device is admitted by a key in that set. The network secret stays in
    // the configuration on this host and goes to no device.
    //
    // Only starts a runtime pinned at build time. Official cores can ignore
    // the strict-data table, so a version or a successful launch is insufficient.
    bool
    start(
      const enrollment_t &enrollment,
      const host_key::key_pair_t &host_key,
      const std::vector<std::string> &authorized_client_keys,
      const std::string &hostname,
      std::string &error
    );

    // Publish the replacement credential file and wait for the verified core
    // to acknowledge its new key set. On failure the caller must stop the core.
    bool
    update_authorized_keys(const std::vector<std::string> &authorized_client_keys, std::string &error);

    // Retains ownership and returns false unless process exit is confirmed.
    bool
    stop();

    // Stop a standalone runtime. A runtime owned by the Windows service
    // stays available for the replacement Sunshine process to adopt.
    void
    release();

  private:
    struct state_t;
    std::unique_ptr<state_t> state_;
  };

}  // namespace remote_connect::easytier
