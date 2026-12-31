#include "settings.h"
#include "easytier.h"
#include "peer_name.h"
#include "peer_url.h"
#include "protected_file.h"
#include "src/config.h"

#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/address_v4.hpp>
#include <algorithm>
#include <charconv>
#include <cctype>
#include <fstream>
#include <iterator>
#include <set>
#include <vector>
#include <nlohmann/json.hpp>

namespace remote_connect {
  namespace {
    using json = nlohmann::json;
    constexpr std::size_t max_size = 128 * 1024;
    const std::pair<const char *, std::string settings_t::*> fields[] = {
      {"virtual_ip", &settings_t::virtual_ip}, {"network_name", &settings_t::network_name},
      {"network_secret", &settings_t::network_secret}, {"peer", &settings_t::peer},
      {"profile", &settings_t::profile},
    };

    auto path() { return easytier::state_directory() / "remote-connect.json"; }

    bool valid(const settings_t &s, const settings_t &effective) {
      std::set<std::string> clients;
      for (const auto &id : s.disabled_clients) {
        const bool valid_id = !id.empty() && id.size() <= 64 &&
                              std::all_of(id.begin(), id.end(), [](unsigned char c) {
                                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                                       (c >= '0' && c <= '9') || c == '-' || c == '_';
                              });
        if (!valid_id || !clients.insert(id).second) return false;
      }
      if (!effective.custom_peer.empty()) {
        const auto normalized = normalize_peer_url(effective.custom_peer);
        if (!normalized || *normalized != effective.custom_peer) return false;
      }
      if (s.custom_backup_peers.size() > 2 || (!s.custom_backup_peers.empty() && s.custom_peer.empty())) return false;
      std::set<std::string> saved;
      if (s.saved_peers.size() > max_saved_peers) return false;
      for (const auto &peer : s.saved_peers) {
        const auto normalized = normalize_peer_url(peer);
        if (!normalized || *normalized != peer || !saved.insert(peer).second) return false;
      }
      std::set<std::string> peer_names;
      for (const auto &[peer, name] : s.peer_names) {
        if (!saved.contains(peer) || name.empty() || !valid_peer_name(name) ||
            std::isspace(static_cast<unsigned char>(name.front())) || std::isspace(static_cast<unsigned char>(name.back())) ||
            !peer_names.insert(peer_name_key(name)).second) return false;
      }
      std::set<std::string> peers;
      if (!s.custom_peer.empty()) {
        if (!saved.contains(s.custom_peer)) return false;
        peers.insert(s.custom_peer);
      }
      for (const auto &peer : s.custom_backup_peers) {
        const auto normalized = normalize_peer_url(peer);
        if (!normalized || *normalized != peer || !saved.contains(peer) || !peers.insert(peer).second) return false;
      }
      if (effective.virtual_ip.empty()) return true;
      boost::system::error_code ec;
      auto ip = boost::asio::ip::make_address_v4(effective.virtual_ip, ec);
      if (ec || ip.to_bytes()[3] != 1) return false;
      return true;
    }

    std::optional<json> read_document() {
      std::error_code ec;
      const auto size = std::filesystem::file_size(path(), ec);
      if (ec || size > max_size) {
        return {};
      }
      std::ifstream in(path(), std::ios::binary);
      std::string bytes(size, '\0');
      if (!in.read(bytes.data(), size) || in.peek() != std::ifstream::traits_type::eof()) {
        return {};
      }
      return json::parse(bytes);
    }

    bool supported_document(const json &doc) {
      if (!doc.is_object() || doc.contains("enabled") || !doc.at("version").is_number_integer()) return false;
      const auto &provider = doc.at("providers").at("easytier");
      if (!provider.is_object()) return false;
      if (doc.at("version") == 2) return provider.at("disabled_clients").is_array();
      // A version 1 host ignores disabled_clients. A paused device in such a
      // file would regain access after a rollback, so pausing requires version 2.
      const bool paused = provider.contains("disabled_clients") && provider.at("disabled_clients").is_array() &&
                          !provider.at("disabled_clients").empty();
      return doc.at("version") == 1 && !paused;
    }

    std::optional<settings_t> read_settings(const json &doc) {
      if (!supported_document(doc)) {
        return {};
      }
      settings_t s;
      const auto &provider = doc.at("providers").at("easytier");
      s.easytier_enabled = provider.at("enabled").get<bool>();
      for (auto [key, member] : fields) provider.at(key).get_to(s.*member);
      if (provider.contains("reset_pending")) {
        if (doc.at("version") != 2 || provider.at("reset_pending") != true ||
            s.virtual_ip.empty() || s.network_name.empty() || s.network_secret.empty()) return {};
        s.reset_pending = true;
      }
      if (provider.contains("custom_peer")) provider.at("custom_peer").get_to(s.custom_peer);
      // Only a pre-catalogue file used peer as its binding. An explicit
      // empty custom_peer must never resurrect a removed legacy binding.
      if (!s.peer.empty() && !provider.contains("custom_peer") && !provider.contains("custom_backup_peers") &&
          !provider.contains("saved_peers") && !provider.contains("peer_names") && !provider.contains("disabled_clients")) {
        s.custom_peer = normalize_peer_url(s.peer).value_or("");
      }
      if (provider.contains("custom_backup_peers")) {
        if (!provider.at("custom_backup_peers").is_array()) return {};
        provider.at("custom_backup_peers").get_to(s.custom_backup_peers);
      }
      if (provider.contains("saved_peers")) {
        if (!provider.at("saved_peers").is_array()) return {};
        provider.at("saved_peers").get_to(s.saved_peers);
      } else {
        if (!s.custom_peer.empty()) s.saved_peers.push_back(s.custom_peer);
        s.saved_peers.insert(s.saved_peers.end(), s.custom_backup_peers.begin(), s.custom_backup_peers.end());
      }
      if (provider.contains("peer_names")) {
        if (!provider.at("peer_names").is_object()) return {};
        provider.at("peer_names").get_to(s.peer_names);
      }
      if (provider.contains("disabled_clients")) {
        if (!provider.at("disabled_clients").is_array()) return {};
        provider.at("disabled_clients").get_to(s.disabled_clients);
      }
      const auto effective = with_startup_overrides(s);
      if (!valid(s, effective)) {
        return {};
      }
      if ((s.virtual_ip.empty() || s.network_name.empty() || s.network_secret.empty()) &&
          std::filesystem::exists(easytier::state_directory() / "remote-host-key.json")) {
        if (effective.virtual_ip.empty() || effective.network_name.empty() || effective.network_secret.empty()) {
          return {};
        }
      }
      return s;
    }
  }

  settings_t with_startup_overrides(settings_t s) {
    const auto &overrides = config::startup_overrides();
    if (auto it = overrides.find("remote_connect_enabled"); it != overrides.end() && !it->second.empty()) {
      s.easytier_enabled = config::to_bool(it->second);
    }
    for (auto [key, member] : fields) {
      if (auto it = overrides.find(std::string("remote_connect_") + key); it != overrides.end() && !it->second.empty()) {
        s.*member = it->second;
      }
    }
    const auto custom_peer = overrides.find("remote_connect_custom_peer");
    const auto legacy_peer = overrides.find("remote_connect_peer");
    if (legacy_peer != overrides.end() && !legacy_peer->second.empty() &&
        (custom_peer == overrides.end() || custom_peer->second.empty())) {
      // The pre-catalogue option named the binding peer. Keep it as the primary
      // binding instead of discarding it as legacy metadata.
      s.custom_peer = normalize_peer_url(legacy_peer->second).value_or(legacy_peer->second);
      std::erase(s.custom_backup_peers, s.custom_peer);
    }
    if (custom_peer != overrides.end() && !custom_peer->second.empty()) {
      // Leave malformed overrides visible to valid() so loading fails closed.
      s.custom_peer = normalize_peer_url(custom_peer->second).value_or(custom_peer->second);
      std::erase(s.custom_backup_peers, s.custom_peer);
    }
    return s;
  }

  static bool store_document(const json &doc) {
    const auto bytes = doc.dump(2) + "\n";
    return bytes.size() <= max_size && protected_file::store(path(), bytes);
  }

  static std::vector<const char *> fill_generated_defaults(json &doc, const settings_t &generated) {
    auto &provider = doc.at("providers").at("easytier");
    std::vector<const char *> written;
    for (auto [key, member] : fields) {
      if (!(generated.*member).empty() && provider.at(key) == "") {
        provider[key] = generated.*member;
        written.push_back(key);
      }
    }
    return written;
  }

  static bool store_generated_fields(const json &doc, const std::vector<const char *> &written) {
    if (written.empty() || store_document(doc)) {
      return true;
    }

    // On POSIX rename may succeed before directory sync reports an error.
    const auto after = read_document();
    if (!after || !supported_document(*after)) {
      return false;
    }
    const auto &saved = after->at("providers").at("easytier");
    const auto &expected = doc.at("providers").at("easytier");
    for (const auto key : written) {
      if (saved.at(key) != expected.at(key)) {
        return false;
      }
    }
    return true;
  }

  bool persist_generated_defaults(const settings_t &generated) {
    try {
      auto doc = read_document();
      if (!doc || !supported_document(*doc)) {
        return false;
      }
      const auto written = fill_generated_defaults(*doc, generated);
      if (!store_generated_fields(*doc, written)) {
        return false;
      }
      const auto &provider = doc->at("providers").at("easytier");
      for (auto [key, member] : fields) {
        if (!(generated.*member).empty() && provider.at(key) != generated.*member) {
          // Keep the running value available if the user restores the empty field.
          return false;
        }
      }
      return true;
    } catch (const std::exception &) {
      // An unreadable edit stays on disk. The service retains the generated values.
      return false;
    }
  }

  bool save_settings(const settings_t &s) {
    try {
      json doc = json::object();
      if (std::filesystem::exists(path())) {
        auto existing = read_document();
        if (!existing || !supported_document(*existing)) {
          return false;
        }
        doc = std::move(*existing);
      }
      // A v1-only host ignores disabled_clients. Keep it offline on rollback
      // until all independent pauses have been lifted or revoked.
      doc["version"] = s.disabled_clients.empty() && !s.reset_pending ? 1 : 2;
      auto &provider = doc["providers"]["easytier"];
      provider["enabled"] = s.easytier_enabled;
      if (s.reset_pending) provider["reset_pending"] = true;
      else provider.erase("reset_pending");
      for (auto [key, member] : fields) {
        provider[key] = s.*member;
      }
      provider["custom_peer"] = s.custom_peer;
      provider["custom_backup_peers"] = s.custom_backup_peers;
      auto saved_peers = s.saved_peers;
      if (saved_peers.empty() && !s.custom_peer.empty()) {
        saved_peers.push_back(s.custom_peer);
        saved_peers.insert(saved_peers.end(), s.custom_backup_peers.begin(), s.custom_backup_peers.end());
      }
      provider["saved_peers"] = saved_peers;
      provider["peer_names"] = s.peer_names;
      provider["disabled_clients"] = s.disabled_clients;
      return read_settings(doc) && store_document(doc);
    } catch (const std::exception &) { return false; }
  }

  std::optional<settings_t> load_settings(bool startup, const settings_t *pending_defaults) {
    try {
      const auto directory = easytier::state_directory();
      if (!protected_file::ensure_directory(directory)) return {};
      if (startup && !std::filesystem::exists(path())) {
        settings_t defaults;
        if (!save_settings(defaults)) return {};
        return defaults;
      }
      auto doc = read_document();
      if (!doc || !supported_document(*doc)) return {};
      if (!pending_defaults) return read_settings(*doc);

      const auto written = fill_generated_defaults(*doc, *pending_defaults);
      const auto candidate = read_settings(*doc);
      return candidate && store_generated_fields(*doc, written) ? candidate : std::nullopt;
    } catch (const std::exception &) {
      // JSON errors can quote input containing credentials.
      return {};
    }
  }
}
