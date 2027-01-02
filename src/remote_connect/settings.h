#pragma once

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace remote_connect {
  inline constexpr std::size_t max_saved_peers = 128;

  struct settings_t {
    bool easytier_enabled = false;
    // Only pre-catalogue files import peer. Binding edits mirror the primary
    // there for older hosts. saved_peers is the local catalogue.
    // custom_peer and custom_backup_peers are the currently bound discovery peers.
    std::string virtual_ip, network_name, network_secret, peer, profile, custom_peer;
    std::vector<std::string> saved_peers;
    std::map<std::string, std::string> peer_names;
    std::vector<std::string> custom_backup_peers;
    std::vector<std::string> disabled_clients;
    // A replacement identity has been persisted. Finish withdrawing the old
    // grants before starting the core, including after an interrupted reset.
    bool reset_pending = false;
    bool operator==(const settings_t &) const = default;
  };

  // Only startup initializes a fresh installation.
  std::optional<settings_t> load_settings(bool startup, const settings_t *pending_defaults = nullptr);
  settings_t with_startup_overrides(settings_t settings);
  bool save_settings(const settings_t &settings);
  // Only the generated identity fields are populated. False leaves them pending.
  bool persist_generated_defaults(const settings_t &generated);
}
