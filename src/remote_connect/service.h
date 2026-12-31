#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

#include "connector_status.h"
#include "credential_transaction.h"
#include "lan_access.h"
#include "lan_enrollment.h"
#include "types.h"

namespace remote_connect {
  // Serialize LAN registration with pairing disable/removal and core changes.
  std::recursive_mutex &
  paired_enrollment_mutex();

  struct lan_enrollment_result_t {
    std::string network_name;
    std::string host_public_key;
    std::string client_public_key;
    std::string client_private_key;
    std::string host_virtual_ipv4;
    std::string client_virtual_ipv4;
    std::vector<std::string> discovery_peers;
    bool latency_first = true;
    std::uint16_t http_port;
  };

  struct pairing_invite_t {
    lan_enrollment_result_t config;
    std::int64_t expires_at;
  };

  std::optional<pairing_invite_t> issue_pairing_invite();
  bool cancel_pairing_invite(std::string_view public_key);
  std::string pairing_invite_id(const connection_source_t &source);

  // Endpoints are normalized socket addresses. The UUID comes from the TLS certificate.
  bool allows_stream(std::string_view local, std::string_view peer, const std::string &client_uuid);

  struct device_access_t {
    std::string uuid;
    bool enabled = true;
  };

  struct peer_configuration_t {
    std::vector<std::string> saved_peers;
    std::map<std::string, std::string> peer_names;
    std::vector<std::string> bound_peers;
  };

  struct status_t {
    bool enabled = false;
    bool running = false;
    bool apply_pending = false;
    bool runtime_state_known = true;
    bool grants_known = false;
    std::string active_invite_id;  // Public ID only, for the local panel.
    bool runtime_available = false;
    bool credentials_configured = false;
    bool peer_overridden = false;
    bool enabled_overridden = false;
    std::string custom_peer;
    std::vector<std::string> saved_peers;
    std::map<std::string, std::string> peer_names;
    std::vector<std::string> custom_peers;
    std::vector<device_access_t> devices;
  };

  std::optional<lan_challenge_t>
  issue_lan_challenge(const lan_client_identity_t &identity);

  // The running core's own virtual adapter, for admitting enrollment requests
  // that arrive through it. std::nullopt while no core runs.
  std::optional<lan_access::tunnel_scope_t>
  tunnel_scope();

  std::optional<lan_enrollment_result_t>
  complete_lan_enrollment(
    const lan_client_identity_t &identity, const lan_bytes_t &challenge,
    const lan_bytes_t &client_public_key, const lan_bytes_t &proof, std::string &approval_code,
    std::string *new_approval_id = nullptr, bool refresh_only = false, bool *grant_revoked = nullptr);

  // Short-lived panel recovery information. Never written to the device record.
  struct approval_receipt_t {
    lan_bytes_t request_id;
    connection_source_t source;
    std::chrono::steady_clock::time_point visible_until;
    bool undone = false;
    std::string pairing_id;
  };
  std::optional<approval_receipt_t>
  recent_lan_approval(std::string_view uuid);
  std::optional<lan_approval_t>
  pending_lan_approval(std::string_view uuid);
  void
  notify_lan_approval(const std::string &uuid, const lan_bytes_t &request_id, const std::string &title, const std::string &message);
  bool
  approve_lan_enrollment(std::string_view uuid, const lan_bytes_t &request_id);
  // Undo only this panel approval, before or after credential delivery.
  bool
  undo_lan_enrollment(std::string_view uuid, const lan_bytes_t &request_id);

  enum class pairing_update_e { success,
    update_failed,
    close_failed,
    restore_failed };

  // Temporarily disabling a GameStream pairing keeps its grant on disk.
  pairing_update_e
  set_lan_pairing_enabled(const std::string &client_uuid, bool enabled);

  // Called under paired_enrollment_mutex() before unpairing. A permanent
  // removal removes its EasyTier credential rather than treating it as paused.
  bool
  revoke_lan_pairing(std::string_view client_uuid);
  // Remove an existing EasyTier grant without changing the GameStream pairing.
  bool
  revoke_device_access(const std::string &uuid);
  bool
  revoke_all_lan_pairings();
  // False means termination was not confirmed and the process remains owned.
  bool
  stop();

  void
  release_for_host_shutdown();

  enum class settings_result_e { applied,
    retry_pending,
    invalid,
    peer_conflict,
    stop_confirmation_required,
    unavailable,
    custom_peer_required,
    startup_override,
    credentials_required };
  settings_result_e
  start_if_enabled();
  settings_result_e
  reload_settings();
  settings_result_e
  set_enabled(bool enabled);
  settings_result_e
  set_custom_peer(std::string peer);
  settings_result_e
  set_custom_peers(std::vector<std::string> peers);
  settings_result_e
  set_peer_configuration(std::vector<std::string> saved_peers, std::vector<std::string> bound_peers);
  settings_result_e
  set_peer_configuration(
    std::vector<std::string> saved_peers, std::map<std::string, std::string> peer_names,
    std::vector<std::string> bound_peers, const std::optional<peer_configuration_t> &expected = std::nullopt,
    bool confirm_stop = false);
  settings_result_e
  set_device_enabled(std::string_view uuid, bool enabled);
  // Revokes every device and replaces the network name and secret, so no device
  // can connect until it is set up again.
  settings_result_e
  reset_network();
  status_t
  status();
  std::optional<connector_status::target_t>
  active_connector_target();
  void
  retry_failed_settings(std::stop_token stop);

  // Read the monotonic clock again after a failed attempt to start its backoff.
  void
    check_runtime(std::chrono::steady_clock::time_point (*clock)());

  void
  supervise_runtime(std::stop_token stop);

  bool
  enabled();

}  // namespace remote_connect
