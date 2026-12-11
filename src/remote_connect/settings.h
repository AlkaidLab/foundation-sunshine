#pragma once

#include <optional>
#include <string>

namespace remote_connect {
  struct settings_t {
    bool easytier_enabled = false;
    std::string virtual_ip, network_name, network_secret, peer, profile;
    bool operator==(const settings_t &) const = default;
  };

  // Only startup may import sunshine.conf or initialize a fresh installation.
  std::optional<settings_t> load_settings(bool startup, const settings_t *pending_defaults = nullptr);
  settings_t with_startup_overrides(settings_t settings);
  bool save_settings(const settings_t &settings);
  // Only the generated identity fields are populated. False leaves them pending.
  bool persist_generated_defaults(const settings_t &generated);
}
