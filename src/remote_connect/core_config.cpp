#include "core_config.h"

#include <algorithm>
#include <cstddef>
#include <utility>

#include <nlohmann/json.hpp>

#include "src/http/types.h"

namespace remote_connect::core_config {
  namespace {
    constexpr std::size_t KEY_HEX_LENGTH = 64;

    // Credentials never run out: the device record says who is authorized.
    constexpr std::int64_t credential_expiry_unix = 4102444800;  // 2100-01-01

    bool
    is_lowercase_hex(std::string_view key) {
      return key.size() == KEY_HEX_LENGTH &&
             std::all_of(key.begin(), key.end(), [](char ch) {
               return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
             });
    }

    std::optional<public_key_t>
    key_from_hex(std::string_view text) {
      if (!is_lowercase_hex(text)) return std::nullopt;
      public_key_t key {};
      for (std::size_t index = 0; index < key.size(); ++index) {
        const auto nibble = [](char ch) -> std::uint8_t {
          return ch <= '9' ? static_cast<std::uint8_t>(ch - '0') : static_cast<std::uint8_t>(ch - 'a' + 10);
        };
        key[index] = static_cast<std::uint8_t>((nibble(text[index * 2]) << 4) | nibble(text[index * 2 + 1]));
      }
      if (std::all_of(key.begin(), key.end(), [](std::uint8_t byte) { return byte == 0; })) return std::nullopt;
      return key;
    }

    std::string
    quoted_list(const std::vector<std::string> &values) {
      std::string out = "[";
      for (std::size_t index = 0; index < values.size(); ++index) {
        if (index != 0) out += ", ";
        out += "\"" + values[index] + "\"";
      }
      return out + "]";
    }

    // A TOML basic string can only contain control characters as escapes.
    std::string
    quoted(const std::string &value) {
      std::string out = "\"";
      out.reserve(value.size() + 2);
      constexpr char hex[] = "0123456789abcdef";
      for (const unsigned char ch : value) {
        if (ch == '\n') {
          out += "\\n";
        }
        else if (ch < 0x20 || ch == 0x7f) {
          out += "\\u00";
          out += hex[ch >> 4];
          out += hex[ch & 0xf];
        }
        else {
          if (ch == '\\' || ch == '"') out.push_back('\\');
          out.push_back(static_cast<char>(ch));
        }
      }
      return out + '"';
    }
  }  // namespace

  std::string
  key_hex(const public_key_t &key) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(key.size() * 2);
    for (const auto byte : key) {
      out.push_back(digits[byte >> 4]);
      out.push_back(digits[byte & 0x0f]);
    }
    return out;
  }

  std::optional<std::string>
  render_credentials(const std::vector<std::string> &keys_hex, std::int64_t now_unix,
                     const std::optional<invitation_t> &invite) {
    nlohmann::json file = nlohmann::json::object();
    const auto add = [&](const std::string &text, std::int64_t expiry) {
      const auto bytes = key_from_hex(text);
      if (!bytes) {
        return false;
      }
      nlohmann::json entry = nlohmann::json::object();
      entry["pubkey"] = web::encode_base64(*bytes);
      entry["groups"] = nlohmann::json::array();
      entry["allow_relay"] = false;
      entry["allowed_proxy_cidrs"] = nlohmann::json::array();
      entry["reusable"] = false;
      entry["expiry_unix"] = expiry;
      entry["created_at_unix"] = now_unix;
      file[text] = std::move(entry);
      return true;
    };
    for (const auto &key : keys_hex) {
      if (!add(key, credential_expiry_unix)) {
        return std::nullopt;
      }
    }
    if (invite && (invite->expiry_unix <= now_unix || file.contains(invite->public_key_hex) ||
                   !add(invite->public_key_hex, invite->expiry_unix))) {
      return std::nullopt;
    }
    return file.dump(2) + "\n";
  }

  std::optional<std::string>
  render_config(const config_t &config, const std::vector<std::string> &authorized_keys) {
    if (config.discovery_peers.size() > 3) return std::nullopt;
    std::vector<std::string> strict_keys;
    strict_keys.reserve(authorized_keys.size());
    for (const auto &key : authorized_keys) {
      if (!key_from_hex(key)) return std::nullopt;
      strict_keys.push_back("0:" + key);
    }

    std::string out;
    out.reserve(1024);
    out += "# Written by Sunshine. It is replaced whenever remote access starts.\n"
           "# Devices are admitted by the public keys in the credential file; the network\n"
           "# secret stays on this host and is given to no device.\n"
           "instance_name = \"Sunshine Remote\"\n"
           "hostname = ";
    out += quoted(config.hostname);
    out += "\nipv4 = \"" + config.virtual_ip + "/24\"\n"
           "dhcp = false\n"
           "listeners = [\"tcp://0.0.0.0:0\", \"udp://0.0.0.0:0\"]\n"
           "\n"
           "exit_nodes = []\n"
           "routes = []\n"
           "proxy_network = []\n"
           "credential_file = ";
    out += quoted(config.credential_file);
    if (!config.credential_reload_event.empty()) {
      out += "\ncredential_reload_event = " + quoted(config.credential_reload_event);
    }
    out += "\ntcp_whitelist = " + quoted_list(config.tcp_ports);
    out += "\nudp_whitelist = " + quoted_list(config.udp_ports);
    out += "\n\n"
           "[network_identity]\n"
           "network_name = ";
    out += quoted(config.network_name);
    out += "\nnetwork_secret = ";
    out += quoted(config.network_secret);
    out += "\n\n"
           "[secure_mode]\n"
           "enabled = true\n"
           "local_private_key = ";
    out += quoted(config.host_private_key);
    out += "\nlocal_public_key = ";
    out += quoted(config.host_public_key);
    out += "\n\n";
    for (const auto &peer : config.discovery_peers) {
      out += "[[peer]]\nuri = " + quoted(peer) + "\n\n";
    }
    out += "[flags]\n";
    if (!config.device_name.empty()) out += "dev_name = " + quoted(config.device_name) + '\n';
    out += "p2p_only = true\n"
           "enable_encryption = true\n"
           "disable_relay_data = true\n"
           "latency_first = ";
    out += (config.latency_first ? "true\n" : "false\n");
    // Allow IPv6 peer transports alongside IPv4. The enrolled overlay stays IPv4.
    out += "enable_ipv6 = true\n"
           "enable_exit_node = false\n"
           "proxy_forward_by_system = false\n"
           "enable_kcp_proxy = false\n"
           "disable_kcp_input = true\n"
           "enable_quic_proxy = false\n"
           "disable_quic_input = true\n"
           "accept_dns = false\n"
           "relay_network_whitelist = \"\"\n\n"
           "[experimental_strict_data]\n"
           "advertise_v1 = true\n"
           "require_v1 = true\n"
           "expected_peer_keys = ";
    out += quoted_list(strict_keys) + '\n';
    return out;
  }

  bool
  matches_after_key_update(std::string_view startup, std::string_view expected) {
    // Sunshine writes only wildcard entries in the final line. Keep every
    // other byte of the generated configuration, including the event name.
    constexpr std::string_view marker = "\nexpected_peer_keys = [";
    const auto offset = expected.rfind(marker);
    if (offset == std::string_view::npos || !startup.starts_with(expected.substr(0, offset + marker.size())) ||
        !startup.ends_with("]\n")) return false;
    auto keys = startup.substr(offset + marker.size());
    keys.remove_suffix(2);
    while (!keys.empty()) {
      constexpr std::size_t entry_length = 3 + KEY_HEX_LENGTH + 1;
      if (keys.size() < entry_length || !keys.starts_with("\"0:") || keys[entry_length - 1] != '"' ||
          !key_from_hex(keys.substr(3, KEY_HEX_LENGTH))) return false;
      keys.remove_prefix(entry_length);
      if (keys.empty()) return true;
      if (!keys.starts_with(", ") || keys.size() == 2) return false;
      keys.remove_prefix(2);
    }
    return true;
  }
}  // namespace remote_connect::core_config
