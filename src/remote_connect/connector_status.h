#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace remote_connect::connector_status {
  // Stable codes shared by the status endpoint and the log.
  enum class failure_e : std::uint8_t {
    none,
    // The loopback management portal refused the connection or dropped it
    // before replying: the core is absent, older, or does not admit this reader.
    core_unreachable,
    timeout,
    protocol,
    unsupported,
    rpc_error,
    owner_mismatch,
  };

  constexpr std::string_view
  describe(failure_e failure) {
    switch (failure) {
      case failure_e::none: return "none";
      case failure_e::core_unreachable: return "core_unreachable";
      case failure_e::timeout: return "timeout";
      case failure_e::protocol: return "protocol";
      case failure_e::unsupported: return "unsupported";
      case failure_e::rpc_error: return "rpc_error";
      case failure_e::owner_mismatch: return "owner_mismatch";
    }
    return "unknown";
  }

  struct target_t {
    std::uint16_t rpc_port;
    std::vector<std::string> bound_peers;
    std::uint32_t process_id;
    // A replacement core can reuse both the port and the process id.
    std::uint64_t generation = 0;

    bool operator==(const target_t &) const = default;
  };

  // One entry of the core's list, with its enum values as the core sent them.
  struct connector_t {
    std::string url;
    std::uint32_t status;
    std::optional<std::uint32_t> failure;
  };

  struct peer_state_t {
    std::string peer;
    std::string state;
    std::optional<std::string> error;
  };

  using snapshot_t = std::vector<peer_state_t>;

  struct result_t {
    failure_e failure = failure_e::none;
    // The Error.error_kind field number the core reported, when it reported one.
    std::optional<std::uint32_t> rpc_error_kind;
    snapshot_t peers;
  };

  // Only the active bindings are reported, in the order applied to the core.
  std::optional<snapshot_t>
  parse(const std::vector<connector_t> &connectors, const std::vector<std::string> &bound_peers);

  // A framed ConnectorManageRpc.ListConnector request for the management portal.
  std::vector<std::uint8_t>
  list_connectors_frame(std::int64_t transaction_id, std::int32_t timeout_ms);

  // Collects the RpcPacket pieces of one reply. Each frame body is fed after
  // its peer manager header.
  class reply_t {
  public:
    explicit reply_t(std::int64_t transaction_id);

    failure_e
    feed(std::span<const std::uint8_t> rpc_packet);

    bool
    complete() const;

    // Decodes the assembled body into the core's list.
    failure_e
    finish(std::vector<connector_t> &connectors, std::optional<std::uint32_t> &rpc_error_kind) const;

  private:
    std::int64_t transaction_id_;
    std::uint32_t total_pieces_ = 0;
    std::size_t received_bytes_ = 0;
    std::vector<std::pair<bool, std::string>> pieces_;
  };

  // One bounded exchange with the core's loopback management portal.
  result_t
  query(const target_t &target, std::chrono::milliseconds budget = std::chrono::milliseconds(500));
}  // namespace remote_connect::connector_status
