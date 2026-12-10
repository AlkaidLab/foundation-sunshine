#include "settings.h"
#include "easytier.h"
#include "protected_file.h"
#include "src/config.h"
#include "src/logging_severity.h"

#include <boost/asio/ip/address_v4.hpp>
#include <fstream>
#include <nlohmann/json.hpp>

namespace remote_connect {
  namespace {
    using json = nlohmann::json;
    constexpr std::size_t max_size = 64 * 1024;
    const std::pair<const char *, std::string settings_t::*> fields[] = {
      {"virtual_ip", &settings_t::virtual_ip}, {"network_name", &settings_t::network_name},
      {"network_secret", &settings_t::network_secret}, {"peer", &settings_t::peer},
      {"profile", &settings_t::profile},
    };

    auto path() { return easytier::state_directory() / "remote-connect.json"; }

    bool valid(const settings_t &s) {
      if (s.virtual_ip.empty()) {
        return true;
      }
      boost::system::error_code ec;
      auto ip = boost::asio::ip::make_address_v4(s.virtual_ip, ec);
      return !ec && ip.to_bytes()[3] == 1;
    }

    std::optional<settings_t> read_settings() {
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
      const auto doc = json::parse(bytes, nullptr, false);
      if (!doc.is_object() || doc.at("version") != 1) {
        return {};
      }
      settings_t s;
      if (!doc.at("enabled").is_null()) {
        s.enabled = doc.at("enabled").get<bool>();
      }
      for (auto [key, member] : fields) doc.at(key).get_to(s.*member);
      const auto effective = with_startup_overrides(s);
      if (!valid(effective)) {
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
      s.enabled = config::to_bool(it->second);
    }
    for (auto [key, member] : fields) {
      if (auto it = overrides.find(std::string("remote_connect_") + key); it != overrides.end() && !it->second.empty()) {
        s.*member = it->second;
      }
    }
    return s;
  }

  bool save_settings(const settings_t &s) {
    try {
      json doc = {{"version", 1}, {"enabled", s.enabled ? json(*s.enabled) : json(nullptr)}};
      for (auto [key, member] : fields) doc[key] = s.*member;
      auto bytes = doc.dump(2) + "\n";
      return valid(with_startup_overrides(s)) && bytes.size() <= max_size && protected_file::store(path(), bytes);
    } catch (const std::exception &) { return false; }
  }

  std::optional<settings_t> load_settings(bool startup) {
    try {
      if (!startup) {
        return read_settings();
      }
      auto disk = config::get_config_snapshot();
      if (!disk) {
        return {};
      }
      settings_t legacy;
      std::map<std::string, std::string> remove;
      auto import = [&](const std::string &name, auto assign) {
        auto key = "remote_connect_" + name;
        if (auto it = disk->find(key); it != disk->end()) {
          assign(it->second);
          remove.emplace(key, "");
        }
      };
      import("enabled", [&](const auto &v) {
        if (!v.empty()) {
          legacy.enabled = config::to_bool(v);
        }
      });
      for (auto [key, member] : fields) import(key, [&](const auto &v) { legacy.*member = v; });

      std::optional<settings_t> result;
      if (std::filesystem::exists(path())) {
        result = read_settings();
      } else {
        // Missing settings on a previously paired host must not rotate credentials.
        if (with_startup_overrides(legacy).network_secret.empty() && std::filesystem::exists(easytier::state_directory() / "remote-host-key.json")) {
          return {};
        }
        if (!save_settings(legacy)) {
          return {};
        }
        result = std::move(legacy);
      }
      if (result && !remove.empty() && !config::update_config_for_migration(remove)) {
        BOOST_LOG(warning) << "Remote connection settings were migrated, but their old entries could not be removed";
      }
      return result;
    } catch (const std::exception &) {
      // JSON errors can quote input containing credentials.
      return {};
    }
  }
}
