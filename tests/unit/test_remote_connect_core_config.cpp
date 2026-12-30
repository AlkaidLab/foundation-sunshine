#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "src/remote_connect/core_config.h"

namespace {
  using namespace remote_connect::core_config;

  const std::string key_a = "0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20";
  const std::string key_b = "ff02030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20";
  // Standard base64 of the bytes 0x01, 0x02, ... 0x20.
  const std::string key_a_base64 = "AQIDBAUGBwgJCgsMDQ4PEBESExQVFhcYGRobHB0eHyA=";

  config_t
  example() {
    config_t config;
    config.hostname = "Sunshine";
    config.virtual_ip = "100.64.10.1";
    config.tcp_ports = { "47984", "47989", "48010" };
    config.udp_ports = { "47998", "47999", "48000", "48010" };
    config.network_name = "remote-network";
    config.network_secret = "remote-secret";
    config.discovery_peers = { "udp://first.example:11010" };
    config.host_private_key = "cHJpdmF0ZQ==";
    config.host_public_key = "cHVibGlj";
    config.credential_file = "C:/Users/Someone/AppData/Roaming/Sunshine/remote-credentials.json";
    return config;
  }

  std::optional<std::size_t>
  line_of(const std::string &text, const std::string &line) {
    const auto position = text.find("\n" + line + "\n");
    if (position == std::string::npos) return std::nullopt;
    return position + 1;
  }

  // Where the first table header of a TOML document starts: a top-level key
  // written after it would belong to that table instead.
  std::size_t
  first_table_of(const std::string &config) {
    return config.find("\n[");
  }
}  // namespace

TEST(RemoteConnectCoreConfig, KeyHexIsSixtyFourLowercaseCharacters) {
  public_key_t key {};
  key[0] = 0x00;
  key[1] = 0x0a;
  key[2] = 0xab;
  key[31] = 0xfe;

  const auto hex = key_hex(key);

  ASSERT_EQ(hex.size(), 64u);
  EXPECT_EQ(hex.substr(0, 6), "000aab");
  EXPECT_EQ(hex.substr(62, 2), "fe");
  EXPECT_EQ(hex.find_first_not_of("0123456789abcdef"), std::string::npos);
}

TEST(RemoteConnectCoreConfig, EveryKeyHasItsOwnHex) {
  public_key_t key {};
  const auto zero = key_hex(key);
  key[31] = 0x01;
  EXPECT_NE(key_hex(key), zero);
}

TEST(RemoteConnectCoreConfig, NoDeviceMeansAnEmptyCredentialFile) {
  const auto file = render_credentials({}, 0);

  ASSERT_TRUE(file.has_value());
  EXPECT_EQ(*file, "{}\n");
}

TEST(RemoteConnectCoreConfig, ACredentialHoldsThePublicKeyAndNothingElseThatGrantsAnything) {
  const auto file = render_credentials({ key_a }, 1800000000);

  ASSERT_TRUE(file.has_value());
  const auto document = nlohmann::json::parse(*file);
  ASSERT_TRUE(document.is_object());
  ASSERT_EQ(document.size(), 1u);
  const auto entry = document.at(key_a);
  EXPECT_EQ(entry.at("pubkey").get<std::string>(), key_a_base64);
  EXPECT_FALSE(entry.contains("secret")) << "EasyTier's credential file contains only client public keys";
  EXPECT_EQ(entry.at("groups"), nlohmann::json::array());
  EXPECT_FALSE(entry.at("allow_relay").get<bool>()) << "a device is not to be relayed";
  EXPECT_EQ(entry.at("allowed_proxy_cidrs"), nlohmann::json::array());
  EXPECT_FALSE(entry.at("reusable").get<bool>());
  EXPECT_EQ(entry.at("created_at_unix").get<std::int64_t>(), 1800000000);
  // 2100-01-01: long after any date this file is read on. The device record,
  // not time, decides whether a device is still authorized.
  EXPECT_EQ(entry.at("expiry_unix").get<std::int64_t>(), 4102444800);
}

TEST(RemoteConnectCoreConfig, InvitationHasIndependentExpiryAndCannotReplaceADevice) {
  const invitation_t invite { key_b, 1300 };
  const auto file = render_credentials({ key_a }, 1000, invite);
  ASSERT_TRUE(file);
  const auto doc = nlohmann::json::parse(*file);
  EXPECT_EQ(doc.at(key_b).at("expiry_unix"), 1300);
  EXPECT_EQ(doc.at(key_a).at("expiry_unix"), 4102444800);
  EXPECT_FALSE(render_credentials({ key_a }, 1300, invite));
  EXPECT_FALSE(render_credentials({ key_b }, 1000, invite));
}

TEST(RemoteConnectCoreConfig, EveryDeviceKeyHasItsOwnEntry) {
  const auto file = render_credentials({ key_b, key_a }, 0);

  ASSERT_TRUE(file.has_value());
  const auto document = nlohmann::json::parse(*file);
  ASSERT_EQ(document.size(), 2u);
  ASSERT_TRUE(document.contains(key_a));
  ASSERT_TRUE(document.contains(key_b));
  EXPECT_NE(document.at(key_a).at("pubkey").get<std::string>(), document.at(key_b).at("pubkey").get<std::string>());
}

TEST(RemoteConnectCoreConfig, AKeyThatIsNotLowercaseHexIsRefusedRatherThanWritten) {
  EXPECT_FALSE(render_credentials({ "0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1F20" }, 0).has_value());
  EXPECT_FALSE(render_credentials({ key_a.substr(0, 63) }, 0).has_value());
  EXPECT_FALSE(render_credentials({ key_a + "0" }, 0).has_value());
  EXPECT_FALSE(render_credentials({ key_a, "zz02030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20" }, 0).has_value());
  // Not a key any device holds, but not one the device record would ever
  // hold either: it must not reach the file if it ever came up.
  EXPECT_FALSE(render_credentials({ std::string(64, '0') }, 0).has_value());
}

TEST(RemoteConnectCoreConfig, TheConfigTellsTheCoreToCheckDeviceKeys) {
  const auto rendered = render_config(example(), {});
  ASSERT_TRUE(rendered.has_value());
  const auto &config = *rendered;

  EXPECT_TRUE(line_of(config, "latency_first = true").has_value());

  const auto first_table = first_table_of(config);
  ASSERT_NE(first_table, std::string::npos);

  // A key written after a table header would belong to that table, so the
  // credential file has to be named before the first one.
  const auto credential_line = line_of(config, "credential_file = \"C:/Users/Someone/AppData/Roaming/Sunshine/remote-credentials.json\"");
  ASSERT_TRUE(credential_line.has_value()) << config;
  EXPECT_LT(*credential_line, first_table) << config;

  const auto secure_mode = config.find("[secure_mode]\nenabled = true\nlocal_private_key = \"cHJpdmF0ZQ==\"\nlocal_public_key = \"cHVibGlj\"\n");
  EXPECT_NE(secure_mode, std::string::npos) << config;

  EXPECT_TRUE(line_of(config, "network_name = \"remote-network\"").has_value()) << config;
  EXPECT_TRUE(line_of(config, "network_secret = \"remote-secret\"").has_value()) << config;
  EXPECT_NE(config.find("[[peer]]\nuri = \"udp://first.example:11010\"\n\n[flags]\n"), std::string::npos) << config;
  EXPECT_EQ(config.find("[[peer]]", config.find("[[peer]]") + 1), std::string::npos) << config;

  // Only Sunshine's own ports.
  EXPECT_TRUE(line_of(config, "tcp_whitelist = [\"47984\", \"47989\", \"48010\"]").has_value()) << config;
  EXPECT_TRUE(line_of(config, "udp_whitelist = [\"47998\", \"47999\", \"48000\", \"48010\"]").has_value()) << config;
  EXPECT_TRUE(line_of(config, "ipv4 = \"100.64.10.1/24\"").has_value()) << config;
  EXPECT_TRUE(line_of(config, "hostname = \"Sunshine\"").has_value()) << config;

  EXPECT_TRUE(line_of(config, "enable_ipv6 = true").has_value()) << config;
  EXPECT_TRUE(line_of(config, "listeners = [\"tcp://0.0.0.0:0\", \"udp://0.0.0.0:0\"]").has_value()) << config;

  // Nothing may be relayed for another node, and nothing is proxied by the
  // operating system.
  EXPECT_TRUE(line_of(config, "p2p_only = true").has_value()) << config;
  EXPECT_TRUE(line_of(config, "enable_encryption = true").has_value()) << config;
  EXPECT_TRUE(line_of(config, "disable_relay_data = true").has_value()) << config;
  EXPECT_TRUE(line_of(config, "enable_exit_node = false").has_value()) << config;
  EXPECT_TRUE(line_of(config, "proxy_forward_by_system = false").has_value()) << config;
}

TEST(RemoteConnectCoreConfig, WritesAtMostThreeDiscoveryPeers) {
  auto config = example();
  config.discovery_peers.push_back("udp://second.example:11010");
  config.discovery_peers.push_back("tcp://third.example:11010");
  const auto rendered = render_config(config, {});
  ASSERT_TRUE(rendered);
  EXPECT_NE(rendered->find("uri = \"udp://first.example:11010\""), std::string::npos);
  EXPECT_NE(rendered->find("uri = \"udp://second.example:11010\""), std::string::npos);
  EXPECT_NE(rendered->find("uri = \"tcp://third.example:11010\""), std::string::npos);
  config.discovery_peers.push_back("udp://fourth.example:11010");
  EXPECT_FALSE(render_config(config, {}).has_value());
}

TEST(RemoteConnectCoreConfig, StrictDataRequiresV1EvenWithoutEnrolledDevices) {
  const auto config = render_config(example(), {});
  ASSERT_TRUE(config.has_value());
  EXPECT_NE(config->find("[experimental_strict_data]\nadvertise_v1 = true\nrequire_v1 = true\nexpected_peer_keys = []\n"),
            std::string::npos);
  EXPECT_TRUE(line_of(*config, "disable_kcp_input = true").has_value());
  EXPECT_TRUE(line_of(*config, "disable_quic_input = true").has_value());
}

TEST(RemoteConnectCoreConfig, OnlyAuthorizedKeysCanCarryStrictData) {
  const auto first = render_config(example(), {key_a, key_b});
  ASSERT_TRUE(first.has_value());
  EXPECT_TRUE(line_of(*first, "expected_peer_keys = [\"0:" + key_a + "\", \"0:" + key_b + "\"]").has_value());

  const auto revoked = render_config(example(), {key_b});
  ASSERT_TRUE(revoked.has_value());
  EXPECT_TRUE(line_of(*revoked, "expected_peer_keys = [\"0:" + key_b + "\"]").has_value());
  EXPECT_EQ(revoked->find(key_a), std::string::npos);
  EXPECT_FALSE(render_config(example(), {key_a, std::string(64, '0')}).has_value());
  EXPECT_FALSE(render_config(example(), {key_a, "invalid"}).has_value());
}

TEST(RemoteConnectCoreConfig, LiveCredentialAdoptionOnlyAllowsTheStartupWildcardListToDiffer) {
  auto value = example();
  value.credential_reload_event = R"(Global\SunshineEasyTier-test-credentials)";
  const auto empty = render_config(value, {});
  const auto startup = render_config(value, {key_a, key_b});
  const auto current = render_config(value, {key_b});
  ASSERT_TRUE(empty && startup && current);
  EXPECT_TRUE(matches_after_key_update(*startup, *current));
  EXPECT_TRUE(matches_after_key_update(*empty, *current));
  EXPECT_TRUE(matches_after_key_update(*current, *empty));
  EXPECT_FALSE(matches_after_key_update(*startup + "[extra]\n", *current));
  auto pinned = *startup;
  pinned.replace(pinned.find("0:" + key_a), 1, "1");
  EXPECT_FALSE(matches_after_key_update(pinned, *current));
  value.discovery_peers = { "udp://changed.example:11010" };
  const auto changed = render_config(value, {key_b});
  ASSERT_TRUE(changed);
  EXPECT_FALSE(matches_after_key_update(*startup, *changed));
}

TEST(RemoteConnectCoreConfig, AManuallySelectedLineDoesNotEnableLatencyFirst) {
  auto value = example();
  value.latency_first = false;
  const auto rendered = render_config(value, {});
  ASSERT_TRUE(rendered);
  EXPECT_TRUE(line_of(*rendered, "latency_first = false").has_value());
}

TEST(RemoteConnectCoreConfig, EveryTopLevelSettingComesBeforeTheFirstTable) {
  auto value = example();
  value.credential_reload_event = R"(Global\SunshineEasyTier-test-credentials)";
  const auto rendered = render_config(value, {});
  ASSERT_TRUE(rendered.has_value());
  const auto &config = *rendered;
  EXPECT_TRUE(line_of(config, R"(credential_reload_event = "Global\\SunshineEasyTier-test-credentials")").has_value());

  const auto first_table = first_table_of(config);
  ASSERT_NE(first_table, std::string::npos);
  for (const auto *setting : { "instance_name", "hostname", "ipv4", "dhcp", "listeners", "exit_nodes", "routes", "proxy_network", "credential_file", "credential_reload_event", "tcp_whitelist", "udp_whitelist" }) {
    const auto position = config.find(std::string("\n") + setting + " = ");
    ASSERT_NE(position, std::string::npos) << setting << " is missing from the configuration";
    EXPECT_LT(position, first_table) << setting << " would end up inside a table";
  }
}

TEST(RemoteConnectCoreConfig, ValuesAreWrittenAsTomlStrings) {
  auto value = example();
  value.hostname = "a \"quoted\" name\\with a newline\nand controls\r\x01\x7f\n";
  value.credential_file = "C:\\Users\\o'brien\\Sunshine\\remote-credentials.json";

  const auto rendered = render_config(value, {});
  ASSERT_TRUE(rendered.has_value());
  const auto &config = *rendered;

  EXPECT_TRUE(line_of(config, "hostname = \"a \\\"quoted\\\" name\\\\with a newline\\nand controls\\u000d\\u0001\\u007f\\n\"").has_value()) << config;
  // Backslashes are escaped, so a path handed over with them reads back the
  // same; Sunshine writes the path with forward slashes all the same.
  EXPECT_TRUE(line_of(config, "credential_file = \"C:\\\\Users\\\\o'brien\\\\Sunshine\\\\remote-credentials.json\"").has_value()) << config;
}

TEST(RemoteConnectCoreConfig, ManagedAdapterNameIsAnEasyTierFlag) {
  auto value = example();
  value.device_name = "Sunshine-ET-test";
  const auto rendered = render_config(value, {});
  ASSERT_TRUE(rendered);
  EXPECT_NE(rendered->find("[flags]\ndev_name = \"Sunshine-ET-test\"\n"), std::string::npos);
}
