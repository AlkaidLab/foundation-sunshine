#pragma once

#include <cstdint>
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

  class runtime_t {
  public:
    runtime_t();
    ~runtime_t();

    runtime_t(const runtime_t &) = delete;
    runtime_t &
    operator=(const runtime_t &) = delete;

    bool
    available() const;

    // The loopback management portal of the running core, for the connector
    // status read. Zero if the process is absent, exiting, or rolling back.
    std::uint16_t
    rpc_port() const;

    // The process id of the running core, for telling a replaced core apart
    // from the one that was queried. Zero under the same conditions.
    std::uint32_t
    process_id() const;

    // The dev_name the running core was started with, for identifying its
    // virtual adapter. Empty when no core is running or it started without one.
    std::string
    device_name() const;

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
    update_authorized_keys(const std::vector<std::string> &authorized_client_keys, std::string &error,
                           const std::optional<core_config::invitation_t> &invite = std::nullopt);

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
