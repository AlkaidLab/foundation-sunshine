#pragma once

#include <chrono>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

#include "credential_transaction.h"
#include "lan_enrollment.h"
#include "types.h"

namespace remote_connect {
  // Serialize LAN registration with pairing disable/removal and core changes.
  std::recursive_mutex &paired_enrollment_mutex();

  struct lan_enrollment_result_t {
    std::string network_name;
    std::string host_public_key;
    std::string host_virtual_ipv4;
    std::string client_virtual_ipv4;
    std::vector<std::string> discovery_peers;
    std::uint16_t http_port;
  };

  std::optional<lan_challenge_t> issue_lan_challenge(const lan_client_identity_t &identity);
  std::optional<lan_enrollment_result_t>
  complete_lan_enrollment(
    const lan_client_identity_t &identity, const lan_bytes_t &challenge,
    const lan_bytes_t &client_public_key, const lan_bytes_t &proof, std::string &approval_code, std::string *new_approval_id = nullptr);

  std::optional<lan_approval_t>
  pending_lan_approval(std::string_view uuid);
  bool
  approve_lan_enrollment(std::string_view uuid, const lan_bytes_t &request_id);

  enum class pairing_update_e { success, update_failed, close_failed, restore_failed };

  // Temporarily disabling a GameStream pairing keeps its grant on disk.
  pairing_update_e set_lan_pairing_enabled(const std::string &client_uuid, bool enabled);

  // Called under paired_enrollment_mutex() before unpairing. A permanent
  // removal revokes its EasyTier key rather than treating it as paused.
  bool revoke_lan_pairing(std::string_view client_uuid);
  bool revoke_all_lan_pairings();
  // False means termination was not confirmed and the process remains owned.
  bool
  stop();

  void
  release_for_host_shutdown();

  enum class settings_result_e { applied, retry_pending, invalid, unavailable };
  settings_result_e start_if_enabled();
  settings_result_e reload_settings();
  void retry_failed_settings(std::stop_token stop);

  // Read the monotonic clock again after a failed attempt to start its backoff.
  void
  check_runtime(std::chrono::steady_clock::time_point (*clock)());

  void
  supervise_runtime(std::stop_token stop);

  bool
  enabled();

}  // namespace remote_connect
