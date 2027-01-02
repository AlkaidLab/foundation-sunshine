#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace remote_connect::core_config {
  using public_key_t = std::array<std::uint8_t, 32>;

  // Lowercase hex for a 32-byte X25519 public key.
  std::string
  key_hex(const public_key_t &key);

  struct invitation_t {
    std::string public_key_hex;
    std::int64_t expiry_unix;
  };

  // The EasyTier core's credential file, as text: one entry per device, named
  // by the device's EasyTier public key given as lowercase hex, and holding
  // that public key in the base64 form the core reads. No entry holds a
  // private key or a secret. Only an invitation has a short expiry.
  //
  // Returns nullopt if a key is not 64 lowercase hex characters or is all
  // zero: the file would then say something other than what the device record
  // says, so the caller must refuse to start rather than write it.
  std::optional<std::string>
  render_credentials(const std::vector<std::string> &keys_hex, std::int64_t now_unix,
                     const std::optional<invitation_t> &invite = std::nullopt);

  // Everything the core is told, besides the credentials: the file it reads
  // them from, the network it serves, and the key it shows to devices.
  struct config_t {
    std::string hostname;
    std::string virtual_ip;
    // The ports remote devices may reach, as text, in the order written.
    std::vector<std::string> tcp_ports;
    std::vector<std::string> udp_ports;
    std::string network_name;
    std::string network_secret;
    std::vector<std::string> discovery_peers;
    bool latency_first = true;
    // Base64 X25519, the form the core reads.
    std::string host_private_key;
    std::string host_public_key;
    std::string credential_file;
    std::string credential_reload_event;
    std::string device_name;
  };

  // The core's configuration file in TOML. In secure mode the core admits a
  // device only by proving knowledge of the network secret or by a public key
  // in the credential file; the secret stays on this host and goes to no
  // device. Require strict-data v1 for all business packets and only admit
  // that data on connections whose key is one of the authorized keys.
  std::optional<std::string>
  render_config(const config_t &config, const std::vector<std::string> &authorized_keys);

  // Only for a core that has acknowledged the live file. The caller must
  // independently check the file against the currently authorized keys.
  bool
  matches_after_key_update(std::string_view startup, std::string_view expected);
}  // namespace remote_connect::core_config
