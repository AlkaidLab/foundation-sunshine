#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace remote_connect::connector_status {
  // What the core last reported about one bound peer.
  struct peer_state_t {
    // The bound peer, as the caller listed it.
    std::string peer;
    // connected, connecting or disconnected; unknown when the file does not
    // describe the peer or names a state this host does not know.
    std::string state;
    // The core's reason for a disconnected peer, when it gave one.
    std::optional<std::string> error;
  };

  struct snapshot_t {
    // One entry per bound peer, in the order the caller listed them.
    std::vector<peer_state_t> peers;
  };

  // Reads the connector status file the EasyTier core writes. Returns nullopt
  // when the file is missing, unreadable, larger than 64 KiB, or not shaped
  // like a status file. The owner removes the file before launching a core,
  // so a file that exists describes the running core. Only `bound_peers` are
  // reported; an entry for any other peer is ignored.
  std::optional<snapshot_t>
  load(const std::filesystem::path &file, const std::vector<std::string> &bound_peers);
}  // namespace remote_connect::connector_status
