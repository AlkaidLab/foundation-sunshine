#pragma once

#include <string>
#include <mutex>
#include <optional>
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
    std::string discovery_peer;
    std::uint16_t http_port;
  };

  std::optional<lan_challenge_t> issue_lan_challenge(const lan_client_identity_t &identity);
  std::optional<lan_enrollment_result_t> complete_lan_enrollment(
    const lan_client_identity_t &identity, const lan_bytes_t &challenge,
    const lan_bytes_t &client_public_key, const lan_bytes_t &proof);

  // Called under paired_enrollment_mutex() before a GameStream client is
  // disabled/unpaired. Refuse the change if access cannot first be closed.
  bool revoke_lan_pairing(std::string_view client_uuid);
  bool revoke_all_lan_pairings();
  // False means termination was not confirmed and the process remains owned.
  bool
  stop();

  void
  start_if_enabled();

}  // namespace remote_connect
