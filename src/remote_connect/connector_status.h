#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace remote_connect::connector_status {
  struct target_t {
    std::uint32_t process_id;
    std::vector<std::string> bound_peers;

    bool operator==(const target_t &) const = default;
  };

  struct peer_state_t {
    std::string peer;
    std::string state;
    std::optional<std::string> error;
  };

  using snapshot_t = std::vector<peer_state_t>;

  // Only report active bindings, in the order applied to the running core.
  std::optional<snapshot_t>
  parse(std::string_view reply, const std::vector<std::string> &bound_peers);

  // One local read from the verified core. A busy or older core may have no reply.
  std::optional<snapshot_t>
  query(const target_t &target);
}  // namespace remote_connect::connector_status
