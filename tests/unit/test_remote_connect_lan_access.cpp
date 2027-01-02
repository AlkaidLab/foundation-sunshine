#include "src/remote_connect/lan_access.h"
#include "src/remote_connect/observations.h"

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
            bool up = true, bool physical = true, bool excluded = false, const char *adapter_name = "") {
    return { ip::make_address_v4(local), prefix, up, physical, excluded, adapter_name };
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

TEST(RemoteConnectLanAccess, AdmitsOnlyTheConfiguredTunnel) {
  const auto host = address("100.64.10.1");
  const auto peer = address("100.64.10.7");
  const lan::tunnel_scope_t scope { ip::make_address_v4("100.64.10.1"), "Sunshine-ET-0123456789abcdef", "EasyTier" };
  const auto own = interface("100.64.10.1", 24, true, false, true, "Sunshine-ET-0123456789abcdef");
  const auto wrong_name = interface("100.64.10.1", 24, true, false, true, "Tailscale");
  const auto wrong_host = interface("100.64.11.1", 24, true, false, true, "Sunshine-ET-0123456789abcdef");
  const auto physical_cgnat = interface("100.64.10.1", 24, true, true, false, "Intel(R) Ethernet");

  // Our own adapter is a tunnel only while the running core vouches for it.
  EXPECT_TRUE(lan::allowed_for_interfaces(host, peer, { own }, scope));
  const auto overlay = lan::classify(host, peer, scope, { own });
  EXPECT_EQ(overlay.kind, remote_connect::source_kind_e::overlay);
  EXPECT_EQ(overlay.provider, "EasyTier");
  using path = telemetry::remote::path_e;
  EXPECT_EQ(remote_connect::stream_path(overlay, false), path::easytier);
  EXPECT_EQ(remote_connect::stream_path(lan::classify(host, peer, scope, { wrong_name }), false), path::unknown);
  EXPECT_EQ(remote_connect::stream_path({}, true), path::wan);
  EXPECT_EQ(overlay.address, "100.64.10.7");
  EXPECT_EQ(lan::classify(host, peer, scope, { wrong_name }).kind, remote_connect::source_kind_e::unknown);
  auto another = scope;
  another.provider = "Other";
  EXPECT_EQ(remote_connect::stream_path(lan::classify(host, peer, another, { own }), false), path::other_overlay);
  EXPECT_EQ(lan::classify(host, peer, another, { own }).provider, "Other");
  const auto local = lan::classify(address("192.168.5.4"), address("::ffff:192.168.5.7"), scope, { interface() });
  EXPECT_EQ(local.kind, remote_connect::source_kind_e::lan);
  EXPECT_TRUE(local.provider.empty());
  EXPECT_EQ(local.address, "192.168.5.7");
  EXPECT_FALSE(lan::allowed_for_interfaces(host, peer, { own }));

  // Outside the /24, self, network and broadcast stay denied.
  EXPECT_FALSE(lan::allowed_for_interfaces(host, address("100.64.11.7"), { own }, scope));
  EXPECT_FALSE(lan::allowed_for_interfaces(host, host, { own }, scope));
  EXPECT_FALSE(lan::allowed_for_interfaces(host, address("100.64.10.0"), { own }, scope));
  EXPECT_FALSE(lan::allowed_for_interfaces(host, address("100.64.10.255"), { own }, scope));

  // The same address under another adapter name, or not a /24, is not ours.
  EXPECT_FALSE(lan::allowed_for_interfaces(host, peer, { wrong_name }, scope));
  EXPECT_FALSE(lan::allowed_for_interfaces(
    host, peer, { interface("100.64.10.1", 25, true, false, true, "Sunshine-ET-0123456789abcdef") }, scope));

  // Another subnet's adapter does not become ours by carrying the name.
  EXPECT_FALSE(lan::allowed_for_interfaces(address("100.64.11.1"), address("100.64.11.7"), { wrong_host }, scope));

  // A physical adapter in CGNAT space is neither a tunnel nor a private LAN.
  EXPECT_FALSE(lan::allowed_for_interfaces(host, peer, { physical_cgnat }, scope));
  EXPECT_FALSE(lan::allowed_for_interfaces(host, peer, { physical_cgnat }));

  // Down or ambiguous own adapter: denied.
  EXPECT_FALSE(lan::allowed_for_interfaces(
    host, peer, { interface("100.64.10.1", 24, false, false, true, "Sunshine-ET-0123456789abcdef") }, scope));
  EXPECT_FALSE(lan::allowed_for_interfaces(host, peer, { own, own }, scope));

  // An unknown device name must never admit another VPN sharing the same address.
  const lan::tunnel_scope_t unnamed { ip::make_address_v4("100.64.10.1"), "", "EasyTier" };
  EXPECT_FALSE(lan::allowed_for_interfaces(host, peer, { own }, unnamed));
  EXPECT_FALSE(lan::allowed_for_interfaces(host, peer, { wrong_name }, unnamed));
  EXPECT_FALSE(lan::allowed_for_interfaces(host, peer, { wrong_host }, unnamed));
  EXPECT_FALSE(lan::allowed_for_interfaces(host, peer, { physical_cgnat }, unnamed));
}

#ifndef _WIN32
TEST(RemoteConnectLanAccess, PlatformWithoutEnumerationFailsClosed) {
  EXPECT_EQ(lan::classify(address("192.168.5.4"), address("192.168.5.7"), std::nullopt).kind, remote_connect::source_kind_e::unknown);
}
#endif
