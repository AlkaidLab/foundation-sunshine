#include "settings.h"
#include "easytier.h"
#include "protected_file.h"
#include "src/config.h"

#include <boost/asio/ip/address_v4.hpp>
#include <fstream>
#include <vector>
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
      return doc.is_object() && doc.at("version") == 1 && !doc.contains("enabled") &&
             doc.at("providers").at("easytier").is_object();
    }

    std::optional<settings_t> read_settings(const json &doc) {
      if (!supported_document(doc)) {
        return {};
      }
      settings_t s;
      const auto &provider = doc.at("providers").at("easytier");
      s.easytier_enabled = provider.at("enabled").get<bool>();
      for (auto [key, member] : fields) provider.at(key).get_to(s.*member);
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
      s.easytier_enabled = config::to_bool(it->second);
    }
    for (auto [key, member] : fields) {
      if (auto it = overrides.find(std::string("remote_connect_") + key); it != overrides.end() && !it->second.empty()) {
        s.*member = it->second;
      }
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
      doc["version"] = 1;
      auto &provider = doc["providers"]["easytier"];
      provider["enabled"] = s.easytier_enabled;
      for (auto [key, member] : fields) {
        provider[key] = s.*member;
      }
      return read_settings(doc) && store_document(doc);
    } catch (const std::exception &) { return false; }
  }

  std::optional<settings_t> load_settings(bool startup, const settings_t *pending_defaults) {
    try {
      const auto directory = easytier::state_directory();
      if (!protected_file::ensure_directory(directory)) return {};
#ifdef _WIN32
      // Existing login scripts may launch the executable before the migration script runs.
      for (const auto name : {"remote-connect.json", "remote-host-key.json", "remote-devices.json", "remote-connect.toml", "remote-credentials.json"}) {
        if (std::filesystem::exists(directory.parent_path() / name)) return {};
      }
#endif
      if (startup && !std::filesystem::exists(path())) {
#ifdef _WIN32
        const auto snapshot = config::get_config_snapshot();
        if (!snapshot) return {};
        for (const auto &entry : *snapshot) {
          if (entry.first.starts_with("remote_connect_")) return {};
        }
#endif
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
