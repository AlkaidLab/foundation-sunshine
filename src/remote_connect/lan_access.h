#pragma once

#include <cstdint>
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
  };

  // Conservative text check for known tunnel, mesh and virtual adapters.
  // This is an additional denial rule, not proof of physical hardware.
  bool
  excluded_adapter_text(std::string_view name_and_description);

  // Pure policy: both addresses must be private IPv4 (including mapped IPv4),
  // and the local address must occur on exactly one suitable interface whose
  // actual prefix also contains the remote address. IPv6 is not yet supported.
  bool
  allowed_for_interfaces(const boost::asio::ip::address &local,
                         const boost::asio::ip::address &remote,
                         const std::vector<interface_address_t> &interfaces) noexcept;

  // Enumerate actual interfaces at the time of the request. Unsupported
  // platforms and enumeration errors fail closed. The addresses must come
  // from the accepted socket, never from HTTP headers or request data.
  // This is not a cryptographic proof of physical proximity: the caller must
  // also authenticate and authorize the paired TLS client.
  bool
  allowed(const boost::asio::ip::address &local, const boost::asio::ip::address &remote) noexcept;
}  // namespace remote_connect::lan_access
