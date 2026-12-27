#include "connector_status.h"

#include "peer_url.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace remote_connect::connector_status {
  namespace {
    // The core writes a few bytes per connector; a larger file is not one it wrote.
    constexpr std::uint64_t max_file_bytes = 64 * 1024;

    // The url crate writes the empty path of a udp:// or tcp:// URL as "/".
    std::string_view
    without_trailing_slash(std::string_view url) {
      if (!url.empty() && url.back() == '/') {
        url.remove_suffix(1);
      }
      return url;
    }

    // The file's contents, or nullopt when it is missing, is not a regular
    // file, cannot be read, or is larger than the core would ever write.
    std::optional<std::string>
    read_file(const std::filesystem::path &file) {
      std::error_code error;
      const bool regular = std::filesystem::is_regular_file(file, error);
      if (error || !regular) {
        return std::nullopt;
      }
      const auto size = std::filesystem::file_size(file, error);
      if (error || size > max_file_bytes) {
        return std::nullopt;
      }
      std::ifstream in(file, std::ios::binary);
      if (!in.is_open()) {
        return std::nullopt;
      }
      std::string contents;
      char buffer[4096];
      while (in.read(buffer, sizeof buffer) || in.gcount() > 0) {
        contents.append(buffer, static_cast<std::size_t>(in.gcount()));
        // The core may be rewriting the file while it is read.
        if (contents.size() > max_file_bytes) {
          return std::nullopt;
        }
      }
      if (in.bad()) {
        return std::nullopt;
      }
      return contents;
    }

    // What the core said about one connector.
    struct connector_t {
      std::string state;
      std::optional<std::string> error;
    };

    // Fills `into` with the connectors of the document by normalized peer
    // URL. Returns false unless the document is shaped the way the core writes
    // it, so that none of it is trusted. The first entry for a peer stands.
    bool
    connectors_from(const nlohmann::json &document, std::map<std::string, connector_t> &into) {
      const auto connectors = document.find("connectors");
      if (connectors == document.end() || !connectors->is_array()) {
        return false;
      }
      for (const auto &entry : *connectors) {
        if (!entry.is_object()) {
          return false;
        }
        const auto url = entry.find("url");
        const auto status = entry.find("status");
        const auto error = entry.find("error");
        if (url == entry.end() || status == entry.end() || error == entry.end()) {
          return false;
        }
        if (!url->is_string() || !status->is_string()) {
          return false;
        }
        if (!error->is_null() && !error->is_string()) {
          return false;
        }
        // An entry whose URL is not a supported peer describes no bound peer.
        const auto peer = normalize_peer_url(without_trailing_slash(url->get<std::string>()));
        if (!peer) {
          continue;
        }
        connector_t connector;
        connector.state = status->get<std::string>();
        // A state this host does not know is reported as unknown rather than guessed at.
        if (connector.state != "connected" && connector.state != "connecting" && connector.state != "disconnected") {
          connector.state = "unknown";
        }
        if (error->is_string()) {
          connector.error = error->get<std::string>();
        }
        into.try_emplace(*peer, std::move(connector));
      }
      return true;
    }
  }  // namespace

  std::optional<snapshot_t>
  load(const std::filesystem::path &file, const std::vector<std::string> &bound_peers) {
    const auto contents = read_file(file);
    if (!contents) {
      return std::nullopt;
    }
    const auto document = nlohmann::json::parse(*contents, nullptr, false);
    if (document.is_discarded() || !document.is_object()) {
      return std::nullopt;
    }

    std::map<std::string, connector_t> reported;
    if (!connectors_from(document, reported)) {
      return std::nullopt;
    }

    snapshot_t snapshot;
    snapshot.peers.reserve(bound_peers.size());
    for (const auto &peer : bound_peers) {
      peer_state_t state;
      state.peer = peer;
      // A bound peer the file does not describe is unknown.
      state.state = "unknown";
      const auto key = normalize_peer_url(peer);
      const auto found = key ? reported.find(*key) : reported.end();
      if (found != reported.end()) {
        state.state = found->second.state;
        state.error = found->second.error;
      }
      snapshot.peers.push_back(std::move(state));
    }
    return snapshot;
  }
}  // namespace remote_connect::connector_status
