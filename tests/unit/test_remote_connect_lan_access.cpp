#include "src/remote_connect/lan_access.h"

#include <boost/asio/ip/address.hpp>
#include <gtest/gtest.h>

namespace {
  namespace ip = boost::asio::ip;
  namespace lan = remote_connect::lan_access;

  ip::address
  address(const char *text) {
    return ip::make_address(text);
  }

  lan::interface_address_t
  interface(const char *local = "192.168.5.4", unsigned prefix = 24,
            bool up = true, bool physical = true, bool excluded = false) {
    return { ip::make_address_v4(local), prefix, up, physical, excluded };
  }
}  // namespace

TEST(RemoteConnectLanAccess, AcceptsOnlyTheActualInterfaceSubnet) {
  const std::vector<lan::interface_address_t> interfaces { interface() };
  EXPECT_TRUE(lan::allowed_for_interfaces(address("192.168.5.4"), address("192.168.5.7"), interfaces));
  EXPECT_FALSE(lan::allowed_for_interfaces(address("192.168.5.4"), address("192.168.6.7"), interfaces));
  EXPECT_FALSE(lan::allowed_for_interfaces(address("192.168.5.5"), address("192.168.5.7"), interfaces));
  EXPECT_FALSE(lan::allowed_for_interfaces(address("192.168.5.4"), address("192.168.5.4"), interfaces));
  EXPECT_FALSE(lan::allowed_for_interfaces(address("192.168.5.4"), address("192.168.5.0"), interfaces));
  EXPECT_FALSE(lan::allowed_for_interfaces(address("192.168.5.4"), address("192.168.5.255"), interfaces));
}

TEST(RemoteConnectLanAccess, NormalizesMappedAddressesButDoesNotAdmitOtherIpv6) {
  const std::vector<lan::interface_address_t> interfaces { interface() };
  EXPECT_TRUE(lan::allowed_for_interfaces(address("::ffff:192.168.5.4"), address("::ffff:192.168.5.7"), interfaces));
  EXPECT_TRUE(lan::allowed_for_interfaces(address("192.168.5.4"), address("::ffff:192.168.5.7"), interfaces));
  EXPECT_FALSE(lan::allowed_for_interfaces(address("::1"), address("::ffff:192.168.5.7"), interfaces));
  EXPECT_FALSE(lan::allowed_for_interfaces(address("::ffff:192.168.5.4"), address("fe80::1"), interfaces));
  EXPECT_FALSE(lan::allowed_for_interfaces(address("::ffff:127.0.0.1"), address("::ffff:127.0.0.2"), interfaces));
}

TEST(RemoteConnectLanAccess, RejectsPublicCgnatLinkLocalAndLoopbackAddresses) {
  EXPECT_FALSE(lan::allowed_for_interfaces(address("192.168.5.4"), address("8.8.8.8"), { interface() }));
  EXPECT_FALSE(lan::allowed_for_interfaces(address("100.64.1.1"), address("100.64.1.2"), { interface("100.64.1.1") }));
  EXPECT_FALSE(lan::allowed_for_interfaces(address("169.254.1.1"), address("169.254.1.2"), { interface("169.254.1.1") }));
  EXPECT_FALSE(lan::allowed_for_interfaces(address("127.0.0.1"), address("127.0.0.2"), { interface("127.0.0.1") }));
  EXPECT_FALSE(lan::allowed_for_interfaces(address("0.0.0.0"), address("192.168.5.7"), { interface() }));
}

TEST(RemoteConnectLanAccess, RejectsIneligibleMissingAndAmbiguousInterfaces) {
  const auto local = address("192.168.5.4");
  const auto remote = address("192.168.5.7");
  EXPECT_FALSE(lan::allowed_for_interfaces(local, remote, {}));
  EXPECT_FALSE(lan::allowed_for_interfaces(local, remote, { interface("192.168.5.4", 24, false) }));
  EXPECT_FALSE(lan::allowed_for_interfaces(local, remote, { interface("192.168.5.4", 24, true, false) }));
  EXPECT_FALSE(lan::allowed_for_interfaces(local, remote, { interface("192.168.5.4", 24, true, true, true) }));
  EXPECT_FALSE(lan::allowed_for_interfaces(local, remote, { interface(), interface("192.168.5.4", 24, false) }));
  EXPECT_FALSE(lan::allowed_for_interfaces(local, remote, { interface(), interface("192.168.5.4", 24, true, false) }));
  EXPECT_TRUE(lan::allowed_for_interfaces(local, remote, { interface(), interface("192.168.6.4", 24, true, false) }));
}

TEST(RemoteConnectLanAccess, RejectsInvalidAndHostOnlyPrefixes) {
  const auto local = address("10.2.3.4");
  const auto remote = address("10.2.3.5");
  EXPECT_TRUE(lan::allowed_for_interfaces(local, remote, { interface("10.2.3.4", 24) }));
  for (const auto prefix : { 0U, 31U, 32U, 33U }) {
    EXPECT_FALSE(lan::allowed_for_interfaces(local, remote, { interface("10.2.3.4", prefix) }));
  }
}

TEST(RemoteConnectLanAccess, ExcludesKnownVirtualAndMeshAdapterNames) {
  for (const auto *name : { "EasyTier", "Easy Tier", "Wintun Userspace Tunnel", "Hyper-V vEthernet", "TAP-Windows Adapter",
                            "Tailscale", "ZeroTier", "VPN Adapter", "NetBird", "WireGuard" }) {
    EXPECT_TRUE(lan::excluded_adapter_text(name)) << name;
  }
  EXPECT_FALSE(lan::excluded_adapter_text("Intel(R) Ethernet Connection"));
  EXPECT_FALSE(lan::excluded_adapter_text("Wireless Network Adapter"));
}

#ifndef _WIN32
TEST(RemoteConnectLanAccess, PlatformWithoutEnumerationFailsClosed) {
  EXPECT_FALSE(lan::allowed(address("192.168.5.4"), address("192.168.5.7")));
}
#endif
