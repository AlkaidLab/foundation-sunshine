#pragma once

#include "types.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/address_v4.hpp>

namespace remote_connect::lan_access {
  // An independently enumerable IPv4 address on a host interface. A matching
  // address that is down, virtual, or unknown still makes the lookup
  // ambiguous; a caller must not silently discard such entries.
  struct interface_address_t {
    boost::asio::ip::address_v4 address;
    unsigned int prefix_length = 0;
    bool up = false;
    bool physical = false;
    bool excluded = true;
    // The adapter's FriendlyName as UTF-8. Empty when it could not be read.
    std::string adapter_name;
  };

  // Conservative text check for known tunnel, mesh and virtual adapters.
  // This is an additional denial rule, not proof of physical hardware.
  bool
  excluded_adapter_text(std::string_view name_and_description);

  // The virtual adapter identified by the running provider. `host`
  // is the runtime's virtual IPv4 address; `adapter_name` is the dev_name the
  // core was started with. Both must match a single virtual adapter.
  struct tunnel_scope_t {
    boost::asio::ip::address_v4 host;
    std::string adapter_name;
    std::string provider;
  };

  // Pure policy: both addresses must be private IPv4 (including mapped IPv4),
  // and the local address must occur on exactly one suitable interface whose
  // actual prefix also contains the remote address. When `tunnel` is given,
  // the local address may instead be that scope's own EasyTier adapter, which
  // must carry `host` as a /24 and the scope's exact name; the
  // remote address must still fall inside that /24. IPv6 is not yet supported.
  bool
  allowed_for_interfaces(const boost::asio::ip::address &local,
                         const boost::asio::ip::address &remote,
                         const std::vector<interface_address_t> &interfaces,
                         const std::optional<tunnel_scope_t> &tunnel = std::nullopt) noexcept;

  // Unknown is displayable for ordinary pairing but never eligible for enrollment.
  connection_source_t
  classify(const boost::asio::ip::address &local, const boost::asio::ip::address &remote,
           const std::optional<tunnel_scope_t> &tunnel, const std::vector<interface_address_t> &interfaces);

  connection_source_t
  classify(const boost::asio::ip::address &local, const boost::asio::ip::address &remote,
           const std::optional<tunnel_scope_t> &tunnel);
}  // namespace remote_connect::lan_access
