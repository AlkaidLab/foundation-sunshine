#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#ifndef _WIN32
  #include <unistd.h>
#endif

#include <gtest/gtest.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>

#include "src/config.h"
#include "src/confighttp/remote_peer_request.h"
#include "src/logging_severity.h"
#include "src/remote_connect/credential_transaction.h"
#include "src/remote_connect/device_record_store.h"
#include "src/remote_connect/easytier.h"
#include "src/remote_connect/host_key.h"
#include "src/remote_connect/observations.h"
#include "src/remote_connect/peer_url.h"
#include "src/remote_connect/service.h"
#include "src/remote_connect/settings.h"
#include "src/tray/tray_state.h"
#include <nlohmann/json.hpp>

#include "test_temp_paths.h"

boost::log::sources::severity_logger<int> verbose;
boost::log::sources::severity_logger<int> warning;
boost::log::sources::severity_logger<int> error;
boost::log::sources::severity_logger<int> info;

namespace nvhttp {
  void cancel_pending_invite(std::string_view) {}
  std::map<std::string, remote_connect::lan_bytes_t> paired_certificates;
  std::set<std::string> disabled_clients;
  bool save_pairing_allowed = true;
  std::string consent_for_phone;

  std::string consume_invite_consent(const std::string &uuid, const std::string &invite_id) {
    if (uuid != "phone" || invite_id.empty() || consent_for_phone != invite_id) return {};
    consent_for_phone.clear();
    return "phone-pairing";
  }

  bool is_client_enabled(const std::string &uuid) {
    return paired_certificates.contains(uuid) && !disabled_clients.contains(uuid);
  }

  bool client_certificate_matches(const std::string &uuid, const remote_connect::lan_bytes_t &sha256) {
    return is_client_enabled(uuid) && paired_certificates.at(uuid) == sha256;
  }

  bool set_client_enabled(const std::string &uuid, bool enabled) {
    if (!paired_certificates.contains(uuid)) return false;
    if (is_client_enabled(uuid) == enabled) return true;
    if (!save_pairing_allowed) return false;
    if (enabled) {
      disabled_clients.erase(uuid);
    }
    else {
      disabled_clients.insert(uuid);
    }
    return true;
  }
}
namespace net {
  std::uint16_t map_port(int) { return 47989; }
}

namespace config {
  std::unordered_map<std::string, std::string> overrides;
  const std::unordered_map<std::string, std::string> &startup_overrides() { return overrides; }
}  // namespace config

namespace {
  using namespace remote_connect;
  using namespace std::chrono_literals;
  using credential_transaction::action_t;
  using credential_transaction::device_t;
  using credential_transaction::event_t;
  using credential_transaction::record_t;
  using credential_transaction::transaction_id_t;

  bool
  valid_generated_network_name(std::string_view value) {
    return value.size() >= 16 && value.size() <= 24 &&
           std::all_of(value.begin(), value.end(), [](unsigned char character) {
             return (character >= 'A' && character <= 'Z') ||
                    (character >= 'a' && character <= 'z') ||
                    (character >= '0' && character <= '9');
           });
  }

  bool runtime_available;
  bool runtime_query_fails = false;
  bool runtime_refresh_allowed = true;
  std::atomic<bool> runtime_stop_allowed = true;
  // Hold a simulated core operation until the test has polled the public API.
  struct runtime_wait_t {
    std::promise<void> entered;
    std::promise<void> resume;

    void wait() {
      entered.set_value();
      EXPECT_EQ(resume.get_future().wait_for(5s), std::future_status::ready);
    }
  };
  runtime_wait_t *refresh_wait = nullptr;
  runtime_wait_t *stop_wait = nullptr;
  bool runtime_exits_after_start = false;
  std::string conflicting_virtual_ip;
  std::atomic<int> runtime_start_failures = 0;
  std::atomic<int> runtime_start_calls = 0;
  int runtime_start_attempts = 0;
  std::chrono::steady_clock::time_point runtime_check_time;
  std::chrono::seconds failed_start_duration {};

  void
  check_runtime_at(std::chrono::steady_clock::time_point time) {
    runtime_check_time = time;
    check_runtime([] { return runtime_check_time; });
  }

  // Every key set the fake core accepted at startup or during a live refresh.
  std::mutex start_keys_mutex;
  std::vector<std::vector<std::string>> start_keys_history;
  std::optional<host_key::public_key_t> last_started_host_key;
  std::string last_started_network_name;
  std::vector<std::string> last_started_discovery_peers;
  bool last_started_latency_first = false;

  // The folder easytier::state_directory() answers with. One fresh folder
  // per test: the service adopts the device record once per location.
  std::filesystem::path appdata_directory;
  std::filesystem::path previous_directory;

  // Every per-test folder lives under one root, and this run removes its own
  // folder at exit, so repeated runs leave a single root in the temp
  // directory instead of one folder per run. On Unix the temp directory is
  // shared by every user, so the root carries the user id: a root another
  // user made with the usual umask could not be written to. The root itself
  // stays: another test process may be creating a folder under it.
  const std::filesystem::path test_appdata_root = [] {
    auto root = std::filesystem::temp_directory_path() / "sunshine-remote-connect-test";
#ifndef _WIN32
    root += "-" + std::to_string(::geteuid());
#endif
    return root;
  }();

  class RemoveTestFolderAtExit {
  public:
    ~RemoveTestFolderAtExit() {
      if (!previous_directory.empty()) {
        test_support::remove_tree_quiet(previous_directory);
      }
    }
  } test_folder_remover;

  device_t
  device(std::string id, std::uint8_t key_fill, std::uint8_t certificate_fill) {
    device_t out;
    out.id = std::move(id);
    out.easytier_public_key.fill(key_fill);
    out.gamestream_certificate_sha256.fill(certificate_fill);
    return out;
  }

  event_t
  transition(action_t action, const record_t &record, transaction_id_t id, std::optional<device_t> candidate = std::nullopt) {
    event_t event;
    event.action = action;
    event.expected_revision = record.revision;
    event.transaction_id = id;
    event.candidate = std::move(candidate);
    return event;
  }

  record_t
  reduced(const record_t &before, const event_t &event) {
    auto after = credential_transaction::reduce(before, event);
    if (!after) throw std::runtime_error("Test transition rejected");
    return *after;
  }

  std::filesystem::path
  device_record_path() {
    return appdata_directory / "remote-devices.json";
  }

  // Builds a stable record holding the given devices, by way of the reducer
  // so it is exactly what the service would have written itself.
  record_t
  stable_record(const std::vector<device_t> &devices) {
    record_t record;
    transaction_id_t::value_type next = 0;
    for (const auto &entry : devices) {
      const transaction_id_t id { ++next };
      record = reduced(record, transition(action_t::prepare_add, record, id, entry));
      record = reduced(record, transition(action_t::add_verified, record, id));
      record = reduced(record, transition(action_t::commit_add, record, id));
      record = reduced(record, transition(action_t::finish_closed, record, id));
    }
    return record;
  }

  std::vector<std::vector<std::string>>
  start_keys() {
    std::lock_guard lock(start_keys_mutex);
    return start_keys_history;
  }

  std::optional<host_key::public_key_t>
  started_host_key() {
    std::lock_guard lock(start_keys_mutex);
    return last_started_host_key;
  }

  std::filesystem::path
  host_key_path() {
    return appdata_directory / "remote-host-key.json";
  }

  void
  configure_remote_connect() {
    remote_connect::stop();
    nvhttp::paired_certificates = {
      {"phone", device("phone", 0x11, 0x43).gamestream_certificate_sha256},
      {"tablet", device("tablet", 0x22, 0x65).gamestream_certificate_sha256},
    };
    nvhttp::disabled_clients.clear();
    nvhttp::save_pairing_allowed = true;
    runtime_available = true;
    runtime_query_fails = false;
    runtime_refresh_allowed = true;
    runtime_stop_allowed = true;
    runtime_exits_after_start = false;
    conflicting_virtual_ip.clear();
    runtime_start_failures.store(0);
    runtime_start_calls.store(0);
    runtime_start_attempts = 0;
    failed_start_duration = 0s;
    {
      std::lock_guard lock(start_keys_mutex);
      start_keys_history.clear();
      last_started_host_key.reset();
      last_started_network_name.clear();
      last_started_discovery_peers.clear();
    }
    std::error_code ignored;
    std::filesystem::remove_all(previous_directory, ignored);
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    static std::atomic<unsigned long long> sequence = 0;
    appdata_directory = test_appdata_root / ("sunshine-remote-connect-" + std::to_string(stamp) + "-" + std::to_string(++sequence));
    previous_directory = appdata_directory;
    appdata_directory /= "remote_connect";
    std::filesystem::create_directories(appdata_directory);

    config::overrides.clear();
    config::nvhttp = {};
    config::nvhttp.sunshine_name = "test-host";
    config::sunshine.username = "test-user";
    config::sunshine.password = "test-password";
    ASSERT_TRUE(save_settings({true, "100.64.10.1", "remote-network", "remote-secret", "", "", "udp://discovery.example:11010"}));
  }
}  // namespace

TEST(RemoteConnectPeerUrl, NormalizesSupportedAddresses) {
  EXPECT_EQ(normalize_peer_url("node.example:11010"), "udp://node.example:11010");
  EXPECT_EQ(normalize_peer_url("UDP://NODE.EXAMPLE.:011010"), "udp://node.example:11010");
  EXPECT_EQ(normalize_peer_url("udp://node。example．com｡:11010"), "udp://node.example.com:11010");
  EXPECT_EQ(normalize_peer_url("tcp://192.0.2.10:443"), "tcp://192.0.2.10:443");
  EXPECT_EQ(normalize_peer_url("udp://[2001:db8::1]:11010"), "udp://[2001:db8::1]:11010");
  EXPECT_EQ(normalize_peer_url("示例.中国:11010"), "udp://xn--fsq092h.xn--fiqs8s:11010");
  EXPECT_EQ(normalize_peer_url("tcp://服务.公司.cn:443"), "tcp://xn--zfr188b.xn--55qx5d.cn:443");
  EXPECT_EQ(normalize_peer_url("udp://xn--fsq092h.xn--fiqs8s:011010"), "udp://xn--fsq092h.xn--fiqs8s:11010");
  EXPECT_NE(normalize_peer_url("udp://node.example:11010"), normalize_peer_url("tcp://node.example:11010"));
}

TEST(RemoteConnectPeerUrl, EquivalentUnicodeLabelsHaveOneDnsName) {
  for (const auto peer : { "BÜCHER.example:11010", "bücher.example:11010", "bu\u0308cher.example:11010" }) {
    EXPECT_EQ(normalize_peer_url(peer), "udp://xn--bcher-kva.example:11010") << peer;
  }
  EXPECT_FALSE(normalize_peer_url("a\u200db.example:11010"));
  EXPECT_FALSE(normalize_peer_url(std::string(64, 'a') + ".example:11010"));
}

TEST(RemoteConnectPeerUrl, RejectsUnsupportedOrAmbiguousAddresses) {
  for (const auto peer : { "https://node.example:11010", "udp://user@node.example:11010",
                           "udp://node.example:0", "udp://node.example:65536",
                           "udp://2001:db8::1:11010", "udp://node.example:11010/path",
                           "udp://node..example:11010", "udp://node.example:" }) {
    EXPECT_FALSE(normalize_peer_url(peer)) << peer;
  }
}

TEST(RemoteConnectPeerUrl, CustomPeerPersistenceUsesNormalizedValue) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);

  ASSERT_EQ(remote_connect::set_custom_peer("UDP://NODE.EXAMPLE.:011010"), settings_result_e::applied);

  const auto saved = load_settings(false);
  ASSERT_TRUE(saved);
  EXPECT_EQ(saved->custom_peer, "udp://node.example:11010");
  EXPECT_EQ(saved->peer, saved->custom_peer);
}

TEST(RemoteConnectPeerUrl, InvalidCustomPeerDoesNotChangeSavedSettings) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  const auto before = load_settings(false);
  ASSERT_TRUE(before);

  EXPECT_EQ(remote_connect::set_custom_peer("https://node.example:11010"), settings_result_e::invalid);

  EXPECT_EQ(load_settings(false), before);
}

namespace config {
  sunshine_t sunshine;
  nvhttp_t nvhttp;

}  // namespace config

namespace remote_connect::easytier {
  struct runtime_t::state_t {
    bool running = false;
    bool launched = false;
  };

  // The fake state folder: a fresh temporary folder per test. The service
  // adopts the device record once per location, so each test starts clean.
  std::filesystem::path
  state_directory() {
    return appdata_directory;
  }

  bool
  virtual_subnet_conflicts(const std::string &virtual_ip) {
    // "*" marks every candidate as overlapping an active local network.
    return conflicting_virtual_ip == "*" || (!conflicting_virtual_ip.empty() && virtual_ip == conflicting_virtual_ip);
  }

  runtime_t::runtime_t():
      state_(std::make_unique<state_t>()) {
  }

  runtime_t::~runtime_t() = default;

  bool
  runtime_t::available() const {
    return runtime_available;
  }

  std::uint16_t
  runtime_t::rpc_port() const {
    return state_->running && !runtime_query_fails ? 15888 : 0;
  }

  std::uint32_t
  runtime_t::process_id() const {
    return state_->running ? 123u : 0u;
  }

  std::string
  runtime_t::device_name() const {
    return state_->running ? std::string { "Sunshine-ET-test" } : std::string {};
  }

  process_state_e
  runtime_t::process_state(std::string &error) {
    if (runtime_query_fails && state_->running) {
      error = "Unable to query process";
      return process_state_e::unknown;
    }
    if (state_->running) return process_state_e::running;
    if (state_->launched) {
      error = "EasyTier core exited unexpectedly (PID 123, exit code 1)";
      return process_state_e::exited;
    }
    return process_state_e::stopped;
  }

  bool
  runtime_t::start(
    const enrollment_t &enrollment,
    const host_key::key_pair_t &host_key,
    const std::vector<std::string> &authorized_client_keys,
    const std::string &,
    std::string &error) {
    ++runtime_start_attempts;
    if (!runtime_available || runtime_start_failures.load() > 0) {
      // A scheduled failure is consumed once, so a later restart can succeed.
      if (runtime_start_failures.load() > 0) runtime_start_failures.fetch_sub(1);
      if (failed_start_duration != 0s) runtime_check_time += failed_start_duration;
      error = installation_required_error;
      return false;
    }
    {
      std::lock_guard lock(start_keys_mutex);
      start_keys_history.push_back(authorized_client_keys);
      last_started_host_key = host_key.public_key;
      last_started_network_name = enrollment.network_name;
      last_started_discovery_peers = enrollment.discovery_peers;
      last_started_latency_first = enrollment.latency_first;
    }
    runtime_start_calls.fetch_add(1);
    state_->launched = true;
    state_->running = !runtime_exits_after_start;
    runtime_exits_after_start = false;
    return true;
  }

  bool
  runtime_t::update_authorized_keys(const std::vector<std::string> &authorized_client_keys, std::string &error,
                                    const std::optional<core_config::invitation_t> &invite) {
    if (refresh_wait) {
      refresh_wait->wait();
    }
    error.clear();
    if (!runtime_refresh_allowed) {
      error = "Credential reload was not acknowledged";
      return false;
    }
    if (!state_->running) {
      error = "EasyTier core is not running";
      return false;
    }
    std::lock_guard lock(start_keys_mutex);
    start_keys_history.push_back(authorized_client_keys);
    if (invite) {
      start_keys_history.back().push_back(invite->public_key_hex);
    }
    return true;
  }

  bool
  runtime_t::stop() {
    if (stop_wait) {
      stop_wait->wait();
    }
    if (!runtime_stop_allowed.load()) return false;
    state_->running = false;
    state_->launched = false;
    return true;
  }

  void
  runtime_t::release() {
    stop();
  }

}  // namespace remote_connect::easytier

TEST(RemoteConnectService, StartupLetsTheRuntimeAdoptBeforeStoppingAnExistingCore) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({device("phone", 0x11, 0x43)})));

  runtime_stop_allowed = false;
  const auto started = start_if_enabled();
  runtime_stop_allowed = true;

  EXPECT_EQ(started, settings_result_e::applied);
  ASSERT_EQ(start_keys().size(), 1U);
  EXPECT_EQ(start_keys().front().size(), 1U);
}

TEST(RemoteConnectService, EnabledWithoutBoundPeerKeepsTheCatalogueAndStaysStopped) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  auto saved = load_settings(false);
  ASSERT_TRUE(saved);
  saved->custom_peer.clear();
  ASSERT_TRUE(save_settings(*saved));

  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);

  EXPECT_FALSE(remote_connect::enabled());
  EXPECT_FALSE(remote_connect::status().enabled);
  EXPECT_EQ(remote_connect::status().saved_peers, saved->saved_peers);
  EXPECT_FALSE(remote_connect::status().running);
  EXPECT_EQ(runtime_start_calls.load(), 0);

  ASSERT_TRUE(saved->easytier_enabled);
  ASSERT_EQ(set_custom_peer(saved->saved_peers.front()), settings_result_e::applied);
  EXPECT_FALSE(load_settings(false)->easytier_enabled);
  EXPECT_FALSE(remote_connect::status().enabled);
  EXPECT_EQ(runtime_start_calls.load(), 0);
  ASSERT_EQ(set_enabled(true), settings_result_e::applied);
  EXPECT_TRUE(remote_connect::status().running);
  EXPECT_EQ(runtime_start_calls.load(), 1);
}

TEST(RemoteConnectService, CannotEnableWithoutCustomDiscoveryPeer) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  auto saved = load_settings(false);
  ASSERT_TRUE(saved);
  saved->custom_peer.clear();
  saved->easytier_enabled = false;
  ASSERT_TRUE(save_settings(*saved));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);

  EXPECT_EQ(remote_connect::set_enabled(true), settings_result_e::custom_peer_required);
  EXPECT_FALSE(remote_connect::status().enabled);
  EXPECT_FALSE(remote_connect::status().running);
  EXPECT_EQ(runtime_start_calls.load(), 0);
}

namespace {
  using action = telemetry::remote::action_e;

  class metric_counts_t {
  public:
    metric_counts_t() {
      counts.fill(0);
      previous = telemetry::remote::observer.exchange(+[](const telemetry::remote::observation_t &event) noexcept {
        ++counts[static_cast<std::size_t>(event.action)];
      });
    }
    ~metric_counts_t() { telemetry::remote::observer.store(previous); }
    int operator[](action key) const { return counts[static_cast<std::size_t>(key)]; }

  private:
    telemetry::remote::observer_t previous;
    static inline std::array<int, static_cast<std::size_t>(action::credential_refresh) + 1> counts {};
  };
}

TEST(RemoteConnectService, InvitationsRotateExpireAndNeverBecomeDeviceGrants) {
  const metric_counts_t counts;
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  EXPECT_FALSE(remote_connect::issue_pairing_invite());
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  const auto permanent = start_keys().back();
  const auto first = remote_connect::issue_pairing_invite();
  ASSERT_TRUE(first);
  EXPECT_NE(first->config.client_virtual_ipv4, first->config.host_virtual_ipv4);
  connection_source_t source { source_kind_e::overlay, "EasyTier", first->config.client_virtual_ipv4, {} };
  EXPECT_EQ(pairing_invite_id(source), first->config.client_public_key);
  source.provider = "Other";
  EXPECT_TRUE(pairing_invite_id(source).empty());
  source.kind = source_kind_e::lan;
  source.provider.clear();
  EXPECT_TRUE(pairing_invite_id(source).empty());
  EXPECT_EQ(start_keys().back().size(), permanent.size() + 1);
  const auto next = remote_connect::issue_pairing_invite();
  ASSERT_TRUE(next);
  ASSERT_NE(first->config.client_public_key, next->config.client_public_key);
  EXPECT_EQ(remote_connect::status().active_invite_id, next->config.client_public_key);
  EXPECT_TRUE(remote_connect::cancel_pairing_invite(first->config.client_public_key));
  auto keys = permanent;
  keys.push_back(next->config.client_public_key);
  EXPECT_EQ(start_keys().back(), keys);
  check_runtime_at(std::chrono::steady_clock::now() + std::chrono::minutes(6));
  EXPECT_EQ(start_keys().back(), permanent);
  EXPECT_TRUE(remote_connect::status().active_invite_id.empty());
  const auto last = remote_connect::issue_pairing_invite();
  ASSERT_TRUE(last);
  EXPECT_TRUE(remote_connect::cancel_pairing_invite(last->config.client_public_key));
  EXPECT_TRUE(remote_connect::cancel_pairing_invite(last->config.client_public_key));
  EXPECT_EQ(counts[action::invite_created], 3);
  EXPECT_EQ(counts[action::invite_replaced], 1);
  EXPECT_EQ(counts[action::invite_cancelled], 1);
  EXPECT_EQ(counts[action::invite_expired], 1);
  EXPECT_EQ(counts[action::config], 1);
  EXPECT_TRUE(remote_connect::status().active_invite_id.empty());
  EXPECT_EQ(start_keys().back(), permanent);
}

TEST(RemoteConnectService, FailedRotationKeepsTheOldIdUntilWithdrawalIsConfirmed) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  const auto permanent = start_keys().back();
  const auto first = issue_pairing_invite();
  ASSERT_TRUE(first);
  const auto &id = first->config.client_public_key;
  runtime_refresh_allowed = false;
  runtime_stop_allowed = false;
  EXPECT_FALSE(issue_pairing_invite());
  EXPECT_EQ(remote_connect::status().active_invite_id, id);
  EXPECT_TRUE(pairing_invite_id({ source_kind_e::overlay, "EasyTier", first->config.client_virtual_ipv4, {} }).empty());
  EXPECT_FALSE(cancel_pairing_invite(id));
  runtime_refresh_allowed = true;
  runtime_stop_allowed = true;
  EXPECT_TRUE(cancel_pairing_invite(id));
  EXPECT_TRUE(remote_connect::status().active_invite_id.empty());
  EXPECT_EQ(start_keys().back(), permanent);
}

TEST(RemoteConnectService, RotationCannotIssueAnInviteAfterStoppingTheCore) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  ASSERT_TRUE(issue_pairing_invite());
  runtime_refresh_allowed = false;
  EXPECT_FALSE(issue_pairing_invite());
  EXPECT_FALSE(tunnel_scope());
  EXPECT_TRUE(remote_connect::status().active_invite_id.empty());
  runtime_refresh_allowed = true;
}

TEST(RemoteConnectService, UnconfirmedWithdrawalKeepsOnlyTheIdForRetry) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  const auto invite = remote_connect::issue_pairing_invite();
  ASSERT_TRUE(invite);
  const auto &id = invite->config.client_public_key;
  runtime_refresh_allowed = false;
  runtime_stop_allowed = false;
  EXPECT_FALSE(remote_connect::cancel_pairing_invite(id));
  EXPECT_EQ(remote_connect::status().active_invite_id, id);
  EXPECT_TRUE(pairing_invite_id({ source_kind_e::overlay, "EasyTier", invite->config.client_virtual_ipv4, {} }).empty());
  runtime_stop_allowed = true;
  runtime_refresh_allowed = true;
  EXPECT_TRUE(remote_connect::cancel_pairing_invite(id));
  EXPECT_TRUE(remote_connect::status().active_invite_id.empty());
  EXPECT_TRUE(remote_connect::cancel_pairing_invite(id));
}

TEST(RemoteConnectService, PermissionRefreshKeepsUnconfirmedInviteWithdrawalRetryable) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({ device("phone", 0x11, 0x43) })));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  const auto invite = issue_pairing_invite();
  ASSERT_TRUE(invite);
  const auto &id = invite->config.client_public_key;
  runtime_refresh_allowed = false;
  runtime_stop_allowed = false;
  EXPECT_FALSE(cancel_pairing_invite(id));
  EXPECT_EQ(set_lan_pairing_enabled("phone", false), pairing_update_e::close_failed);
  EXPECT_EQ(remote_connect::status().active_invite_id, id);
  EXPECT_FALSE(cancel_pairing_invite(id));
  runtime_refresh_allowed = true;
  runtime_stop_allowed = true;
  EXPECT_EQ(set_lan_pairing_enabled("phone", false), pairing_update_e::success);
  EXPECT_TRUE(remote_connect::status().active_invite_id.empty());
  EXPECT_TRUE(start_keys().back().empty());
}

TEST(RemoteConnectService, FailedInviteWithdrawalClosesTheOldCore) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  const auto permanent = start_keys().back();
  const auto invite = remote_connect::issue_pairing_invite();
  ASSERT_TRUE(invite);
  runtime_refresh_allowed = false;
  EXPECT_TRUE(remote_connect::cancel_pairing_invite(invite->config.client_public_key));
  EXPECT_FALSE(remote_connect::tunnel_scope());
  runtime_refresh_allowed = true;
  const auto now = std::chrono::steady_clock::now();
  check_runtime_at(now);
  check_runtime_at(now + std::chrono::seconds(3));
  ASSERT_TRUE(remote_connect::tunnel_scope());
  EXPECT_EQ(start_keys().back(), permanent);
}

TEST(RemoteConnectService, StreamRequiresAnEnabledGrantOnlyOnTheManagedTunnel) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  const auto phone = device("phone", 0x11, 0x43);
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({phone})));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  const auto invite = issue_pairing_invite();
  ASSERT_TRUE(invite);
  const auto &host = invite->config.host_virtual_ipv4;
  const auto &guest = invite->config.client_virtual_ipv4;
  const auto paired = host.substr(0, host.rfind('.') + 1) + std::to_string(lan_client_octet(phone.gamestream_certificate_sha256));
  ASSERT_TRUE(nvhttp::is_client_enabled("tablet"));
  EXPECT_TRUE(allows_stream("192.168.5.1", "192.168.5.2", "tablet"));
  EXPECT_FALSE(allows_stream(host, guest, "tablet"));
  EXPECT_FALSE(allows_stream(host, paired, "tablet"));
  EXPECT_FALSE(allows_stream(host, paired, ""));
  EXPECT_FALSE(allows_stream(host, guest, "phone"));
  EXPECT_TRUE(allows_stream(host, paired, "phone"));
  ASSERT_TRUE(cancel_pairing_invite(invite->config.client_public_key));
  EXPECT_FALSE(allows_stream(host, guest, "tablet"));
  EXPECT_TRUE(allows_stream(host, paired, "phone"));
  runtime_query_fails = true;
  EXPECT_FALSE(allows_stream(host, paired, "phone"));
  runtime_query_fails = false;
  ASSERT_EQ(set_device_enabled("phone", false), settings_result_e::applied);
  EXPECT_FALSE(allows_stream(host, paired, "phone"));
  EXPECT_TRUE(allows_stream("192.168.5.1", "192.168.5.2", "phone"));
  ASSERT_EQ(set_device_enabled("phone", true), settings_result_e::applied);
  EXPECT_TRUE(allows_stream(host, paired, "phone"));
  nvhttp::paired_certificates.at("phone").fill(0x38);
  EXPECT_FALSE(allows_stream(host, paired, "phone"));
}

TEST(RemoteConnectService, TunnelScopeTracksTheRunningCore) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  EXPECT_FALSE(remote_connect::tunnel_scope().has_value());

  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  const auto scope = remote_connect::tunnel_scope();
  ASSERT_TRUE(scope.has_value());
  const auto settings = load_settings(false);
  ASSERT_TRUE(settings);
  EXPECT_EQ(scope->host.to_string(), settings->virtual_ip);
  EXPECT_EQ(scope->adapter_name, "Sunshine-ET-test");
  EXPECT_EQ(scope->provider, "EasyTier");

  ASSERT_TRUE(remote_connect::stop());
  EXPECT_FALSE(remote_connect::tunnel_scope().has_value());
}

TEST(RemoteConnectService, StartupPeerAllowsReenablingWithoutSavingTheTemporaryAddress) {
  for (const auto key : { "remote_connect_peer", "remote_connect_custom_peer" }) {
    SCOPED_TRACE(key);
    ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
    auto saved = *load_settings(false);
    saved.custom_peer.clear();
    saved.saved_peers.clear();
    ASSERT_TRUE(save_settings(saved));
    config::overrides[key] = "node.example:11010";
    ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
    ASSERT_TRUE(remote_connect::status().running);
    ASSERT_EQ(set_enabled(false), settings_result_e::applied);
    EXPECT_FALSE(remote_connect::status().running);
    EXPECT_TRUE(remote_connect::status().peer_overridden);
    EXPECT_TRUE(remote_connect::status().custom_peers.empty());
    EXPECT_FALSE(active_connector_target());
    ASSERT_EQ(set_enabled(true), settings_result_e::applied);
    EXPECT_TRUE(remote_connect::status().running);
    EXPECT_EQ(last_started_discovery_peers, std::vector<std::string> { "udp://node.example:11010" });
    const auto target = active_connector_target();
    ASSERT_TRUE(target);
    EXPECT_EQ(target->bound_peers, last_started_discovery_peers);
    EXPECT_EQ(target->rpc_port, 15888u);
    ASSERT_EQ(set_enabled(false), settings_result_e::applied);
    ASSERT_EQ(set_enabled(true), settings_result_e::applied);
    const auto replacement = active_connector_target();
    ASSERT_TRUE(replacement);
    EXPECT_EQ(target->process_id, 123u);
    EXPECT_EQ(replacement->process_id, target->process_id);
    EXPECT_EQ(replacement->rpc_port, target->rpc_port);
    EXPECT_EQ(replacement->bound_peers, target->bound_peers);
    EXPECT_NE(*replacement, *target);
    EXPECT_EQ(load_settings(false), saved);
  }
}

TEST(RemoteConnectService, FirstSavedBindingKeepsAnActiveStartupPeerRunning) {
  for (const auto key : { "remote_connect_peer", "remote_connect_custom_peer" }) {
    SCOPED_TRACE(key);
    ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
    auto saved = *load_settings(false);
    saved.custom_peer.clear();
    saved.saved_peers.clear();
    ASSERT_TRUE(save_settings(saved));
    config::overrides[key] = "temporary.example:11010";
    ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
    ASSERT_TRUE(remote_connect::status().running);

    const std::string peer = "udp://saved.example:11010";
    ASSERT_EQ(set_peer_configuration({ peer }, {}, { peer }, peer_configuration_t {}), settings_result_e::applied);
    saved.peer = saved.custom_peer = peer;
    saved.saved_peers = { peer };
    EXPECT_EQ(load_settings(false), saved);
    EXPECT_TRUE(remote_connect::status().enabled);
    EXPECT_TRUE(remote_connect::status().running);
    EXPECT_EQ(runtime_start_calls.load(), 1);
    EXPECT_EQ(last_started_discovery_peers, std::vector<std::string> { "udp://temporary.example:11010" });
  }
}

TEST(RemoteConnectService, ConflictingStartupSwitchRejectsWritesInBothDirections) {
  for (const auto forced : { true, false }) {
    ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
    auto saved = *load_settings(false);
    saved.easytier_enabled = forced;
    ASSERT_TRUE(save_settings(saved));
    config::overrides["remote_connect_enabled"] = forced ? "yes" : "off";
    ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
    EXPECT_EQ(set_enabled(!forced), settings_result_e::startup_override);
    EXPECT_EQ(load_settings(false), saved);
    const auto state = remote_connect::status();
    EXPECT_TRUE(state.enabled_overridden);
    EXPECT_EQ(state.enabled, forced);
    EXPECT_EQ(state.running, forced);
  }
}

enum class enrollment_case_e { host_confirmation, existing_grant, invitation, combined_pin, undo_before_delivery, undo_after_delivery, expire_notice, cancel_invite };
class RemoteConnectLanEnrollment: public testing::TestWithParam<enrollment_case_e> {};

TEST_P(RemoteConnectLanEnrollment, PairedLanProofPersistsAndRevocationClosesTheDevice) {
  const metric_counts_t counts;
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  auto fixture = *load_settings(false);
  fixture.custom_backup_peers = { "tcp://backup-one.example:11010", "udp://backup-two.example:11010" };
  fixture.saved_peers.clear();
  ASSERT_TRUE(save_settings(fixture));
  const bool existing_grant = GetParam() == enrollment_case_e::existing_grant;
  if (existing_grant) {
    ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({device("phone", 0x11, 0x43)})));
  }
  remote_connect::start_if_enabled();
  ASSERT_GT(runtime_start_calls.load(), 0);
  lan_client_identity_t identity {"phone", {}};
  identity.certificate_sha256.fill(0x43);
  const bool undo_before = GetParam() == enrollment_case_e::undo_before_delivery;
  const bool undo_after = GetParam() == enrollment_case_e::undo_after_delivery;
  const bool combined = GetParam() == enrollment_case_e::combined_pin;
  const bool invited = GetParam() == enrollment_case_e::invitation || combined || undo_after || GetParam() == enrollment_case_e::cancel_invite;
  const auto invite = invited ? issue_pairing_invite() : std::nullopt;
  ASSERT_EQ(invite.has_value(), invited);
  identity.source = { source_kind_e::lan, {}, "192.168.5.7", {} };
  if (invited) {
    identity.source = { source_kind_e::overlay, "EasyTier", invite->config.client_virtual_ipv4, invite->config.client_public_key };
  }
  const auto challenge = issue_lan_challenge(identity);
  ASSERT_TRUE(challenge);
  lan_bytes_t private_key {};
  private_key.fill(0x57);
  using key_t = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
  using ctx_t = std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)>;
  key_t client(EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, private_key.data(), private_key.size()), EVP_PKEY_free);
  ASSERT_TRUE(client);
  lan_bytes_t public_key {};
  std::size_t length = public_key.size();
  ASSERT_EQ(EVP_PKEY_get_raw_public_key(client.get(), public_key.data(), &length), 1);
  ASSERT_EQ(length, public_key.size());
  std::string approval_code;
  std::string new_approval_id;
  bool grant_revoked = false;
  const auto enroll = [&](const lan_challenge_t &current, std::optional<lan_enrollment_result_t> &result, bool refresh_only = false) {
    key_t host(EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr, current.host_ephemeral_public_key.data(), 32), EVP_PKEY_free);
    ctx_t derive(EVP_PKEY_CTX_new(client.get(), nullptr), EVP_PKEY_CTX_free);
    ASSERT_TRUE(host);
    ASSERT_TRUE(derive);
    lan_bytes_t shared {};
    std::size_t shared_size = shared.size();
    ASSERT_EQ(EVP_PKEY_derive_init(derive.get()), 1);
    ASSERT_EQ(EVP_PKEY_derive_set_peer(derive.get(), host.get()), 1);
    ASSERT_EQ(EVP_PKEY_derive(derive.get(), shared.data(), &shared_size), 1);
    constexpr char label[] = "SUNSHINE-VPLUS-LAN-ENROLL-V1";
    std::vector<std::uint8_t> transcript(label, label + sizeof(label));
    transcript.insert(transcript.end(), current.challenge.begin(), current.challenge.end());
    transcript.insert(transcript.end(), current.host_ephemeral_public_key.begin(), current.host_ephemeral_public_key.end());
    transcript.insert(transcript.end(), public_key.begin(), public_key.end());
    lan_bytes_t proof {};
    unsigned int produced = 0;
    ASSERT_NE(HMAC(EVP_sha256(), shared.data(), static_cast<int>(shared.size()), transcript.data(), transcript.size(), proof.data(), &produced), nullptr);
    ASSERT_EQ(produced, proof.size());
    approval_code.clear();
    result = complete_lan_enrollment(identity, current.challenge, public_key, proof, approval_code, &new_approval_id, refresh_only, &grant_revoked);
  };
  std::optional<lan_enrollment_result_t> result;
  nvhttp::consent_for_phone = combined ? identity.source.invite_id : "";
  enroll(*challenge, result, existing_grant);
  EXPECT_FALSE(grant_revoked);
  if (combined) {
    EXPECT_TRUE(nvhttp::consent_for_phone.empty());
    EXPECT_EQ(counts[action::approval_requested], 0);
    EXPECT_EQ(counts[action::approval_accepted], 1);
    const auto receipt = recent_lan_approval(identity.uuid);
    ASSERT_TRUE(receipt);
    EXPECT_EQ(receipt->pairing_id, "phone-pairing");
  } else if (!existing_grant) {
    ASSERT_FALSE(result);
    EXPECT_TRUE(device_record_store::load(device_record_path()).record.active.empty());
    const auto pending = pending_lan_approval(identity.uuid);
    ASSERT_TRUE(pending);
    EXPECT_FALSE(revoke_device_access(identity.uuid));
    ASSERT_TRUE(pending_lan_approval(identity.uuid));
    EXPECT_EQ(pending_lan_approval(identity.uuid)->request_id, pending->request_id);
    EXPECT_EQ(pending->identity.source, identity.source);
    EXPECT_EQ(approval_code, format_lan_hex(pending->request_id).substr(0, 8));
    EXPECT_EQ(new_approval_id, format_lan_hex(pending->request_id));
    tray_state::set_streaming("Game");
    notify_lan_approval(identity.uuid, pending->request_id, "Approval", "Review");
    const auto notice = tray_state::get().notification;
    ASSERT_TRUE(notice.active);
    EXPECT_EQ(notice.action, "open_remote-approval/" + new_approval_id);
    EXPECT_EQ(tray_state::to_json().at("status"), "notification");
    if (GetParam() == enrollment_case_e::expire_notice || GetParam() == enrollment_case_e::cancel_invite) {
      const auto now = std::chrono::steady_clock::now();
      check_runtime_at(now + 1min);
      EXPECT_EQ(tray_state::get().notification.id, notice.id);
      if (invite) {
        ASSERT_TRUE(cancel_pairing_invite(invite->config.client_public_key));
      } else {
        check_runtime_at(now + 3min);
      }
      EXPECT_FALSE(pending_lan_approval(identity.uuid));
      EXPECT_EQ(tray_state::to_json().at("status"), "streaming");
      // A delayed HTTP handler must not publish the stale action again.
      notify_lan_approval(identity.uuid, pending->request_id, "Approval", "Review");
      EXPECT_FALSE(tray_state::get().notification.active);
      tray_state::set_idle();
      return;
    }
    const auto retry_challenge = issue_lan_challenge(identity);
    ASSERT_TRUE(retry_challenge);
    enroll(*retry_challenge, result);
    EXPECT_FALSE(result);
    EXPECT_TRUE(new_approval_id.empty());
    EXPECT_EQ(approval_code, format_lan_hex(pending->request_id).substr(0, 8));
    // Neither an unrelated device nor a stale confirmation can approve this request.
    EXPECT_FALSE(approve_lan_enrollment("tablet", pending->request_id));
    EXPECT_FALSE(approve_lan_enrollment(identity.uuid, retry_challenge->challenge));
    EXPECT_EQ(tray_state::get().notification.id, notice.id);
    if (undo_before) tray_state::set_pairing_required("Other device");
    EXPECT_TRUE(device_record_store::load(device_record_path()).record.active.empty());
    if (invite) {
      EXPECT_EQ(start_keys().back(), std::vector<std::string> { invite->config.client_public_key });
    } else {
      EXPECT_TRUE(start_keys().back().empty());
    }
    EXPECT_FALSE(recent_lan_approval(identity.uuid));
    if (invite) {
      EXPECT_FALSE(allows_stream(invite->config.host_virtual_ipv4, identity.source.address, identity.uuid));
    }
    ASSERT_TRUE(approve_lan_enrollment(identity.uuid, pending->request_id));
    if (undo_before) {
      EXPECT_EQ(tray_state::get().notification.action, "open_pin");
      tray_state::clear_pairing_required();
    }
    EXPECT_FALSE(tray_state::get().notification.active);
    EXPECT_EQ(tray_state::to_json().at("status"), "streaming");
    tray_state::set_idle();
    // Approval alone is not a device grant. The client still has to complete enrollment.
    if (invite) {
      EXPECT_FALSE(allows_stream(invite->config.host_virtual_ipv4, identity.source.address, identity.uuid));
    }
    const auto receipt = recent_lan_approval(identity.uuid);
    ASSERT_TRUE(receipt);
    EXPECT_EQ(receipt->source, identity.source);
    EXPECT_EQ(receipt->request_id, pending->request_id);
    EXPECT_TRUE(approve_lan_enrollment(identity.uuid, pending->request_id));
    EXPECT_FALSE(approve_lan_enrollment(identity.uuid, retry_challenge->challenge));
    EXPECT_EQ(counts[action::approval_requested], 1);
    EXPECT_EQ(counts[action::approval_accepted], 1);
    EXPECT_EQ(counts[action::invite_used], invite ? 1 : 0);
    EXPECT_FALSE(recent_lan_approval("tablet"));
    EXPECT_FALSE(undo_lan_enrollment("tablet", pending->request_id));
    EXPECT_FALSE(undo_lan_enrollment(identity.uuid, retry_challenge->challenge));
    if (undo_before) {
      ASSERT_TRUE(undo_lan_enrollment(identity.uuid, pending->request_id));
      EXPECT_TRUE(undo_lan_enrollment(identity.uuid, pending->request_id));
      EXPECT_EQ(counts[action::approval_undone], 1);
      EXPECT_FALSE(recent_lan_approval(identity.uuid));
      EXPECT_FALSE(approve_lan_enrollment(identity.uuid, pending->request_id));
      const auto next = issue_lan_challenge(identity);
      ASSERT_TRUE(next);
      enroll(*next, result);
      ASSERT_FALSE(result);
      EXPECT_TRUE(device_record_store::load(device_record_path()).record.active.empty());
      const auto replacement = pending_lan_approval(identity.uuid);
      ASSERT_TRUE(replacement);
      ASSERT_NE(replacement->request_id, pending->request_id);
      ASSERT_TRUE(approve_lan_enrollment(identity.uuid, replacement->request_id));
      EXPECT_FALSE(approve_lan_enrollment(identity.uuid, pending->request_id));
      EXPECT_FALSE(undo_lan_enrollment(identity.uuid, pending->request_id));
    }
    const auto approved_challenge = issue_lan_challenge(identity);
    ASSERT_TRUE(approved_challenge);
    enroll(*approved_challenge, result);
    ASSERT_TRUE(result);
    EXPECT_TRUE(allows_stream(result->host_virtual_ipv4, result->client_virtual_ipv4, identity.uuid));
    if (invite) {
      EXPECT_FALSE(allows_stream(result->host_virtual_ipv4, identity.source.address, identity.uuid));
    }
    if (undo_after) {
      ASSERT_TRUE(recent_lan_approval(identity.uuid));
      EXPECT_TRUE(approve_lan_enrollment(identity.uuid, pending->request_id));
      ASSERT_EQ(device_record_store::load(device_record_path()).record.active.size(), 1u);
      ASSERT_TRUE(undo_lan_enrollment(identity.uuid, pending->request_id));
      EXPECT_FALSE(allows_stream(result->host_virtual_ipv4, result->client_virtual_ipv4, identity.uuid));
      const auto revision = device_record_store::load(device_record_path()).record.revision;
      EXPECT_TRUE(undo_lan_enrollment(identity.uuid, pending->request_id));
      EXPECT_EQ(counts[action::approval_undone], 1);
      EXPECT_EQ(device_record_store::load(device_record_path()).record.revision, revision);
      EXPECT_TRUE(device_record_store::load(device_record_path()).record.active.empty());
      EXPECT_TRUE(start_keys().back().empty());
      EXPECT_TRUE(remote_connect::status().active_invite_id.empty());
      EXPECT_FALSE(recent_lan_approval(identity.uuid));
      EXPECT_FALSE(approve_lan_enrollment(identity.uuid, pending->request_id));
      identity.source = { source_kind_e::lan, {}, "192.168.5.7", {} };
      const auto refresh = issue_lan_challenge(identity);
      ASSERT_TRUE(refresh);
      enroll(*refresh, result, true);
      EXPECT_FALSE(result);
      EXPECT_TRUE(grant_revoked);
      enroll(*refresh, result, true);
      EXPECT_FALSE(result);
      EXPECT_FALSE(grant_revoked);
      EXPECT_TRUE(approval_code.empty());
      EXPECT_TRUE(new_approval_id.empty());
      EXPECT_FALSE(pending_lan_approval(identity.uuid));
      const auto next = issue_lan_challenge(identity);
      ASSERT_TRUE(next);
      enroll(*next, result);
      EXPECT_FALSE(result);
      EXPECT_TRUE(pending_lan_approval(identity.uuid));
      return;
    }
  }
  ASSERT_TRUE(result);
  EXPECT_TRUE(approval_code.empty());
  EXPECT_TRUE(new_approval_id.empty());
  EXPECT_EQ(counts[action::enrollment_success], existing_grant ? 0 : 1);
  EXPECT_FALSE(pending_lan_approval(identity.uuid));
  const auto active_host_key = started_host_key();
  ASSERT_TRUE(active_host_key);
  EXPECT_EQ(result->host_public_key, format_lan_hex(*active_host_key));
  EXPECT_EQ(result->network_name, "remote-network");
  EXPECT_EQ(result->host_virtual_ipv4, "100.64.10.1");
  EXPECT_EQ(result->client_virtual_ipv4, "100.64.10." + std::to_string(lan_client_octet(identity.certificate_sha256)));
  const std::vector<std::string> expected_peers {
    "udp://discovery.example:11010",
    "tcp://backup-one.example:11010",
    "udp://backup-two.example:11010",
  };
  EXPECT_EQ(last_started_discovery_peers, expected_peers);
  EXPECT_EQ(result->discovery_peers, expected_peers);
  EXPECT_EQ(result->http_port, 47989);
  const auto stored = device_record_store::load(device_record_path());
  ASSERT_EQ(stored.record.active.size(), 1u);
  EXPECT_EQ(stored.record.active.at(identity.uuid).gamestream_certificate_sha256, identity.certificate_sha256);
  const auto enrolled_public_key = parse_lan_hex(result->client_public_key);
  ASSERT_TRUE(enrolled_public_key);
  EXPECT_EQ(stored.record.active.at(identity.uuid).easytier_public_key, *enrolled_public_key);
  EXPECT_EQ(runtime_start_calls.load(), 1);
  if (invite) {
    EXPECT_NE(result->client_public_key, invite->config.client_public_key);
    const std::vector<std::string> handover { result->client_public_key, invite->config.client_public_key };
    EXPECT_EQ(start_keys().back(), handover);
    check_runtime_at(std::chrono::steady_clock::now() + std::chrono::seconds(16));
    EXPECT_TRUE(remote_connect::status().active_invite_id.empty());
    identity.source = { source_kind_e::lan, {}, "192.168.5.7", {} };
  }
  EXPECT_EQ(start_keys().back(), std::vector<std::string> { result->client_public_key });
  const auto enrolled_private_key = parse_lan_hex(result->client_private_key);
  ASSERT_TRUE(enrolled_private_key);
  EXPECT_EQ(stored.record.active.at(identity.uuid).easytier_private_key, *enrolled_private_key);
  EXPECT_EQ(host_key::public_key_of(*enrolled_private_key), enrolled_public_key);
  if (existing_grant) {
    EXPECT_EQ(start_keys().front(), std::vector<std::string> { std::string(64, '1') });
    EXPECT_NE(result->client_public_key, std::string(64, '1'));
    EXPECT_EQ(stored.record.phase, credential_transaction::phase_t::stable);
  }
  std::optional<lan_enrollment_result_t> retry;
  enroll(*challenge, retry);
  EXPECT_FALSE(retry);

  const auto saved_key = host_key::load(host_key_path()).private_key;
  ASSERT_TRUE(saved_key);
  ASSERT_TRUE(std::filesystem::remove(host_key_path()));
  const auto new_challenge = issue_lan_challenge(identity);
  ASSERT_TRUE(new_challenge);
  const auto previous_starts = runtime_start_calls.load();
  // The proof key can change without rotating the host-issued credential.
  private_key.fill(0x6f);
  client.reset(EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, private_key.data(), private_key.size()));
  ASSERT_TRUE(client);
  ASSERT_EQ(EVP_PKEY_get_raw_public_key(client.get(), public_key.data(), &length), 1);
  enroll(*new_challenge, retry);
  ASSERT_TRUE(retry);
  EXPECT_EQ(retry->client_public_key, result->client_public_key);
  EXPECT_EQ(retry->client_private_key, result->client_private_key);
  EXPECT_EQ(device_record_store::load(device_record_path()).record.revision, stored.record.revision);
  EXPECT_EQ(retry->host_public_key, format_lan_hex(*active_host_key));
  EXPECT_FALSE(std::filesystem::exists(host_key_path()));
  EXPECT_EQ(runtime_start_calls.load(), previous_starts);
  ASSERT_TRUE(host_key::store(host_key_path(), *saved_key));
  ASSERT_TRUE(revoke_lan_pairing(identity.uuid));
  EXPECT_EQ(runtime_start_calls.load(), previous_starts);
  EXPECT_TRUE(device_record_store::load(device_record_path()).record.active.empty());
  EXPECT_TRUE(start_keys().back().empty());

  // A failed GameStream unpair leaves the certificate enabled.
  const auto after_revoke = issue_lan_challenge(identity);
  ASSERT_TRUE(after_revoke);
  enroll(*after_revoke, retry);
  EXPECT_FALSE(retry);
  EXPECT_TRUE(pending_lan_approval(identity.uuid));
  EXPECT_TRUE(device_record_store::load(device_record_path()).record.active.empty());
  EXPECT_TRUE(start_keys().back().empty());
}

INSTANTIATE_TEST_SUITE_P(Authorization, RemoteConnectLanEnrollment,
  testing::Values(enrollment_case_e::host_confirmation, enrollment_case_e::existing_grant, enrollment_case_e::invitation,
                  enrollment_case_e::undo_before_delivery, enrollment_case_e::undo_after_delivery,
                  enrollment_case_e::expire_notice, enrollment_case_e::cancel_invite, enrollment_case_e::combined_pin),
  [](const auto &info) {
    if (info.param == enrollment_case_e::combined_pin) return "ExplicitPinConsent";
    if (info.param == enrollment_case_e::expire_notice) return "UnattendedApprovalExpires";
    if (info.param == enrollment_case_e::cancel_invite) return "CancelledInviteClearsNotice";
    if (info.param == enrollment_case_e::undo_before_delivery) return "UndoBeforeDelivery";
    if (info.param == enrollment_case_e::undo_after_delivery) return "UndoAfterDelivery";
    if (info.param == enrollment_case_e::invitation) return "RemoteInvitation";
    if (info.param == enrollment_case_e::existing_grant) return "ExistingPublicKeyOnly";
    return "HostConfirmation";
  });

TEST(RemoteConnectService, OnlyPreCatalogueFilesImportTheLegacyBinding) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  const auto path = appdata_directory / "remote-connect.json";
  auto doc = nlohmann::json::parse(std::ifstream(path));
  auto &provider = doc.at("providers").at("easytier");
  for (const auto key : { "custom_peer", "custom_backup_peers", "saved_peers", "peer_names", "disabled_clients" }) {
    provider.erase(key);
  }
  provider["peer"] = "TCP://LEGACY.example:011010";
  std::ofstream(path) << doc;
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  const std::vector<std::string> legacy { "tcp://legacy.example:11010" };
  EXPECT_EQ(last_started_discovery_peers, legacy);
  EXPECT_EQ(remote_connect::status().saved_peers, legacy);
  ASSERT_EQ(set_custom_peer(""), settings_result_e::applied);
  EXPECT_TRUE(load_settings(false)->peer.empty());
  EXPECT_TRUE(load_settings(false)->saved_peers.empty());
}

TEST(RemoteConnectService, ExplicitEmptyBindingIgnoresLegacyPeer) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  auto saved = load_settings(false);
  ASSERT_TRUE(saved);
  saved->custom_peer.clear();
  saved->saved_peers.clear();
  saved->peer = "tcp://legacy.example:11010";
  ASSERT_TRUE(save_settings(*saved));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  EXPECT_EQ(reload_settings(), settings_result_e::applied);
  EXPECT_EQ(runtime_start_calls.load(), 0);
  EXPECT_TRUE(remote_connect::status().custom_peers.empty());
}

TEST(RemoteConnectService, CustomPeerIsUsedAsTheSingleDiscoveryPeer) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  auto saved = load_settings(false);
  ASSERT_TRUE(saved);
  saved->custom_peer = "udp://public.example:11010";
  saved->saved_peers.clear();
  ASSERT_TRUE(save_settings(*saved));

  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  ASSERT_EQ(last_started_discovery_peers.size(), 1U);
  EXPECT_EQ(last_started_discovery_peers.front(), "udp://public.example:11010");
}

TEST(RemoteConnectService, CustomPeerListAcceptsUpToThreeBoundPeersAndKeepsItsOrder) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  const std::vector<std::string> peers {
    "one.example:11010",
    "tcp://two.example:11010",
    "udp://three.example:11010",
  };

  ASSERT_EQ(remote_connect::set_custom_peers(peers), settings_result_e::applied);

  const auto state = remote_connect::status();
  EXPECT_EQ(state.custom_peers, (std::vector<std::string> {
    "udp://one.example:11010",
    "tcp://two.example:11010",
    "udp://three.example:11010",
  }));
  EXPECT_EQ(last_started_discovery_peers, state.custom_peers);
  const auto saved = load_settings(false);
  ASSERT_TRUE(saved);
  EXPECT_EQ(saved->custom_peer, "udp://one.example:11010");
  EXPECT_EQ(saved->custom_backup_peers, (std::vector<std::string> {
    "tcp://two.example:11010",
    "udp://three.example:11010",
  }));
}

TEST(RemoteConnectService, PeerCatalogueCanContainMoreThanThreeWhileBindingStaysLimited) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  const std::vector<std::string> saved {
    "one.example:11010", "two.example:11010", "three.example:11010", "four.example:11010",
  };
  const std::vector<std::string> bound { "two.example:11010", "four.example:11010" };
  auto equivalent_peer_spelling = saved;
  equivalent_peer_spelling.front() = "UDP://ONE.example.:011010";
  ASSERT_EQ(remote_connect::set_peer_configuration(equivalent_peer_spelling, bound), settings_result_e::applied);
  const auto state = remote_connect::status();
  EXPECT_EQ(state.saved_peers, (std::vector<std::string> {
    "udp://one.example:11010", "udp://two.example:11010", "udp://three.example:11010", "udp://four.example:11010",
  }));
  EXPECT_EQ(state.custom_peers, (std::vector<std::string> { "udp://two.example:11010", "udp://four.example:11010" }));
  ASSERT_EQ(remote_connect::set_peer_configuration(saved,
              std::map<std::string, std::string> {
                { "udp://one.example:11010", "节点甲" },
                { "udp://two.example:11010", "节点乙" },
              }, bound), settings_result_e::applied);
  EXPECT_EQ(remote_connect::status().peer_names.at("udp://one.example:11010"), "节点甲");
  EXPECT_EQ(remote_connect::status().peer_names.at("udp://two.example:11010"), "节点乙");
  ASSERT_EQ(remote_connect::set_peer_configuration(equivalent_peer_spelling, bound), settings_result_e::applied);
  EXPECT_EQ(remote_connect::status().peer_names.at("udp://one.example:11010"), "节点甲");
  EXPECT_EQ(remote_connect::status().peer_names.at("udp://two.example:11010"), "节点乙");
  const auto starts_after_binding = runtime_start_calls.load();
  ASSERT_EQ(remote_connect::set_peer_configuration(saved,
              std::map<std::string, std::string> {
                { "udp://one.example:11010", "家中节点" },
                { "udp://two.example:11010", "备用节点" },
              }, bound), settings_result_e::applied);
  EXPECT_EQ(runtime_start_calls.load(), starts_after_binding);
  auto peers_after_remove = saved;
  peers_after_remove.erase(peers_after_remove.begin() + 1);
  const std::vector<std::string> bound_after_remove { "udp://four.example:11010" };
  ASSERT_EQ(remote_connect::set_peer_configuration(peers_after_remove, bound_after_remove), settings_result_e::applied);
  ASSERT_EQ(remote_connect::status().peer_names.size(), 1U);
  EXPECT_FALSE(remote_connect::status().peer_names.contains("udp://two.example:11010"));
  EXPECT_EQ(remote_connect::status().custom_peers, bound_after_remove);
  EXPECT_EQ(runtime_start_calls.load(), starts_after_binding + 1);
  EXPECT_EQ(last_started_discovery_peers, bound_after_remove);
  ASSERT_EQ(remote_connect::set_peer_configuration(saved,
              std::map<std::string, std::string> {
                { "udp://one.example:11010", "重复名称" },
                { "udp://two.example:11010", "重复名称" },
              }, bound), settings_result_e::invalid);
  ASSERT_EQ(remote_connect::set_peer_configuration(
              { "udp://xn--fsq092h.xn--fiqs8s:11010", "示例.中国:11010" },
              { "udp://xn--fsq092h.xn--fiqs8s:11010" }), settings_result_e::invalid);
  auto expanded_catalogue = saved;
  expanded_catalogue.emplace_back("five.example:11010");
  ASSERT_EQ(remote_connect::set_peer_configuration(expanded_catalogue, bound_after_remove), settings_result_e::applied);
  EXPECT_EQ(runtime_start_calls.load(), starts_after_binding + 1);
  EXPECT_EQ(remote_connect::status().saved_peers.size(), 5U);
  ASSERT_EQ(remote_connect::set_peer_configuration(expanded_catalogue, bound), settings_result_e::applied);
  EXPECT_EQ(runtime_start_calls.load(), starts_after_binding + 2);
  EXPECT_EQ(last_started_discovery_peers, state.custom_peers);
  EXPECT_EQ(remote_connect::status().custom_peers, state.custom_peers);
  EXPECT_EQ(remote_connect::set_peer_configuration(expanded_catalogue,
              { "one.example:11010", "two.example:11010", "three.example:11010", "four.example:11010" }), settings_result_e::invalid);
  auto oversized_catalogue = expanded_catalogue;
  for (std::size_t index = oversized_catalogue.size(); index <= remote_connect::max_saved_peers; ++index) {
    oversized_catalogue.emplace_back("node-" + std::to_string(index) + ".example:11010");
  }
  EXPECT_EQ(remote_connect::set_peer_configuration(oversized_catalogue, bound), settings_result_e::invalid);
  ASSERT_EQ(remote_connect::set_peer_configuration(expanded_catalogue, {}), settings_result_e::applied);
  EXPECT_FALSE(remote_connect::status().enabled);
  EXPECT_TRUE(remote_connect::status().custom_peers.empty());
  EXPECT_EQ(remote_connect::status().saved_peers.size(), 5U);
}

TEST(RemoteConnectPeerRequest, EveryWriteRequiresTheOriginalCatalogue) {
  using confighttp::configuration::parse_remote_peer_request;
  for (const auto body : { R"({"peer":"one.example:11010"})", R"({"peers":[]})",
         R"({"peers":[],"boundPeers":[],"peerNames":{}})",
         R"({"peers":[],"confirmStop":true})", R"({"peers":[],"expected":null})",
         R"({"peers":[],"expected":{"peers":[],"boundPeers":[]}})" }) {
    EXPECT_FALSE(parse_remote_peer_request(body)) << body;
  }
}

TEST(RemoteConnectPeerRequest, ShorthandPreservesNamesAndChecksStopAndConflicts) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  const auto state = remote_connect::status();
  const std::map<std::string, std::string> names { { state.custom_peer, "Home" } };
  ASSERT_EQ(set_peer_configuration(state.saved_peers, names, state.custom_peers), settings_result_e::applied);
  const nlohmann::json base {
    { "peers", state.saved_peers },
    { "peerNames", names },
    { "boundPeers", state.custom_peers },
  };
  const auto submit = [&](nlohmann::json input) {
    input["expected"] = base;
    const auto update = confighttp::configuration::parse_remote_peer_request(input.dump());
    if (!update) return settings_result_e::invalid;
    const auto &peers = update->peers;
    return set_peer_configuration(peers.saved_peers, peers.peer_names, peers.bound_peers, update->expected, update->confirm_stop);
  };
  EXPECT_EQ(submit(base), settings_result_e::applied);
  EXPECT_EQ(submit({ { "peer", "discovery.example:11010" } }), settings_result_e::applied);
  EXPECT_EQ(remote_connect::status().peer_names, names);
  nlohmann::json clear { { "peers", nlohmann::json::array() } };
  EXPECT_EQ(submit(clear), settings_result_e::stop_confirmation_required);
  EXPECT_TRUE(remote_connect::status().running);
  clear["confirmStop"] = true;
  EXPECT_EQ(submit(clear), settings_result_e::applied);
  EXPECT_FALSE(remote_connect::status().running);
  EXPECT_EQ(submit(clear), settings_result_e::peer_conflict);
}

TEST(RemoteConnectService, PeerEditorRejectsOutdatedCataloguesNamesAndBindingOrder) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  const auto initial = remote_connect::status();
  const peer_configuration_t base { initial.saved_peers, initial.peer_names, initial.custom_peers };
  const std::string backup = "tcp://backup.example:443";
  const std::vector<std::string> both { initial.custom_peer, backup };
  const std::map<std::string, std::string> names { { backup, "Backup" } };

  ASSERT_EQ(set_peer_configuration(both, {}, base.bound_peers, base), settings_result_e::applied);
  EXPECT_EQ(set_peer_configuration(base.saved_peers, { { initial.custom_peer, "Old tab" } }, base.bound_peers, base),
            settings_result_e::peer_conflict);
  EXPECT_EQ(load_settings(false)->saved_peers, both);
  EXPECT_EQ(runtime_start_calls.load(), 1);

  const peer_configuration_t unnamed { both, {}, base.bound_peers };
  ASSERT_EQ(set_peer_configuration(both, names, base.bound_peers, unnamed), settings_result_e::applied);
  EXPECT_EQ(set_peer_configuration(both, {}, both, unnamed), settings_result_e::peer_conflict);
  EXPECT_EQ(load_settings(false)->peer_names, names);
  EXPECT_EQ(runtime_start_calls.load(), 1);

  ASSERT_EQ(set_peer_configuration(both, names, both), settings_result_e::applied);
  const peer_configuration_t before_switch { both, names, both };
  const std::vector<std::string> reversed { backup, initial.custom_peer };
  ASSERT_EQ(set_peer_configuration(both, names, reversed, before_switch), settings_result_e::applied);
  const auto latest = load_settings(false);
  EXPECT_EQ(set_peer_configuration(both, {}, both, before_switch), settings_result_e::peer_conflict);
  EXPECT_EQ(load_settings(false), latest);
  EXPECT_EQ(remote_connect::status().custom_peers, reversed);
  EXPECT_EQ(last_started_discovery_peers, reversed);
  EXPECT_EQ(runtime_start_calls.load(), 3);
}

TEST(RemoteConnectService, PeerEditorCanReloadAnExternalEditWithoutApplyingOtherSettings) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  const auto initial = remote_connect::status();
  const peer_configuration_t base { initial.saved_peers, initial.peer_names, initial.custom_peers };
  auto edited = load_settings(false);
  ASSERT_TRUE(edited);
  edited->peer_names[initial.custom_peer] = "External";
  edited->easytier_enabled = false;
  ASSERT_TRUE(save_settings(*edited));

  EXPECT_EQ(set_peer_configuration({}, {}, {}, base), settings_result_e::peer_conflict);
  const auto latest = remote_connect::status();
  EXPECT_EQ(latest.peer_names, edited->peer_names);
  EXPECT_TRUE(latest.enabled);
  EXPECT_TRUE(latest.running);
  EXPECT_EQ(load_settings(false), edited);
  const peer_configuration_t refreshed { latest.saved_peers, latest.peer_names, latest.custom_peers };
  EXPECT_EQ(set_peer_configuration(latest.saved_peers, {}, latest.custom_peers, refreshed), settings_result_e::applied);
  EXPECT_TRUE(load_settings(false)->peer_names.empty());
  EXPECT_FALSE(load_settings(false)->easytier_enabled);
  EXPECT_TRUE(remote_connect::status().enabled);
  EXPECT_TRUE(remote_connect::status().running);
  EXPECT_EQ(runtime_start_calls.load(), 1);
  ASSERT_EQ(reload_settings(), settings_result_e::applied);
  EXPECT_FALSE(remote_connect::status().running);
}

TEST(RemoteConnectService, PeerEditsKeepUnappliedBindingsIdentityAndPermissionsSeparate) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({ device("phone", 0x11, 0x43) })));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  const auto original_peers = last_started_discovery_peers;
  const auto original_keys = start_keys();
  ASSERT_EQ(original_keys.size(), 1u);
  ASSERT_EQ(original_keys.front().size(), 1u);
  const auto original_network = last_started_network_name;

  auto edited = load_settings(false);
  ASSERT_TRUE(edited);
  edited->network_name = "edited-network";
  edited->disabled_clients = { "phone" };
  edited->custom_peer = "udp://another.example:11010";
  edited->saved_peers.push_back(edited->custom_peer);
  ASSERT_TRUE(save_settings(*edited));

  const auto listed = remote_connect::status();
  const peer_configuration_t base { listed.saved_peers, listed.peer_names, listed.custom_peers };
  const std::map<std::string, std::string> names { { edited->custom_peer, "Another node" } };
  ASSERT_EQ(set_peer_configuration(base.saved_peers, names, base.bound_peers, base), settings_result_e::applied);
  EXPECT_EQ(start_keys(), original_keys);
  EXPECT_EQ(last_started_discovery_peers, original_peers);
  EXPECT_EQ(runtime_start_calls.load(), 1);

  const peer_configuration_t renamed { base.saved_peers, names, base.bound_peers };
  ASSERT_EQ(set_peer_configuration(base.saved_peers, names, base.saved_peers, renamed), settings_result_e::applied);
  EXPECT_EQ(last_started_discovery_peers, base.saved_peers);
  EXPECT_EQ(last_started_network_name, original_network);
  EXPECT_EQ(start_keys().back(), original_keys.back());
  EXPECT_EQ(runtime_start_calls.load(), 2);
  ASSERT_EQ(reload_settings(), settings_result_e::applied);
  EXPECT_EQ(last_started_network_name, edited->network_name);
  EXPECT_TRUE(start_keys().back().empty());
}

TEST(RemoteConnectService, RenamingDuringRetryLeavesTheAcceptedRestartPending) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  runtime_start_failures = 1;
  ASSERT_EQ(start_if_enabled(), settings_result_e::retry_pending);
  const auto listed = remote_connect::status();
  const peer_configuration_t base { listed.saved_peers, listed.peer_names, listed.custom_peers };
  const std::map<std::string, std::string> names { { listed.custom_peer, "Renamed" } };
  const auto attempts = runtime_start_attempts;
  EXPECT_EQ(set_peer_configuration(base.saved_peers, names, base.bound_peers, base), settings_result_e::retry_pending);
  EXPECT_EQ(runtime_start_attempts, attempts);
  EXPECT_TRUE(remote_connect::status().apply_pending);
  EXPECT_EQ(load_settings(false)->peer_names, names);
  ASSERT_EQ(reload_settings(), settings_result_e::applied);
  EXPECT_TRUE(remote_connect::status().running);
  EXPECT_EQ(remote_connect::status().peer_names, names);
}

TEST(RemoteConnectService, UnbindingAfterAnotherEditorEnablesTheHostRequiresConfirmationBeforeWriting) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  ASSERT_EQ(set_enabled(false), settings_result_e::applied);
  const auto paused = remote_connect::status();
  const peer_configuration_t base { paused.saved_peers, paused.peer_names, paused.custom_peers };
  ASSERT_EQ(set_enabled(true), settings_result_e::applied);
  const auto before = load_settings(false);
  ASSERT_TRUE(before);
  const auto starts = runtime_start_calls.load();
  EXPECT_EQ(set_peer_configuration({}, {}, {}, base), settings_result_e::stop_confirmation_required);
  EXPECT_EQ(load_settings(false), before);
  EXPECT_TRUE(remote_connect::status().running);
  EXPECT_EQ(runtime_start_calls.load(), starts);

  ASSERT_EQ(set_peer_configuration({}, {}, {}, base, true), settings_result_e::applied);
  EXPECT_FALSE(remote_connect::status().running);
  EXPECT_FALSE(load_settings(false)->easytier_enabled);
  EXPECT_TRUE(load_settings(false)->saved_peers.empty());
}

TEST(RemoteConnectService, UnbindCannotPromiseAStopOverForcedStartupSettings) {
  for (const auto key : { "remote_connect_peer", "remote_connect_custom_peer" }) {
    SCOPED_TRACE(key);
    ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
    config::overrides[key] = "temporary.example:11010";
    config::overrides["remote_connect_enabled"] = "yes";
    ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
    const auto before = load_settings(false);
    const auto listed = remote_connect::status();
    const peer_configuration_t base { listed.saved_peers, listed.peer_names, listed.custom_peers };
    EXPECT_EQ(set_peer_configuration({}, {}, {}, base, true), settings_result_e::startup_override);
    EXPECT_EQ(load_settings(false), before);
    EXPECT_TRUE(remote_connect::status().running);
  }
}

TEST(RemoteConnectService, AConfirmedStopStillChecksTheOriginalBindings) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  const auto listed = remote_connect::status();
  const peer_configuration_t base { listed.saved_peers, listed.peer_names, listed.custom_peers };
  ASSERT_EQ(set_custom_peer("udp://new.example:11010"), settings_result_e::applied);
  const auto before = load_settings(false);
  EXPECT_EQ(set_peer_configuration({}, {}, {}, base, true), settings_result_e::peer_conflict);
  EXPECT_EQ(load_settings(false), before);
  EXPECT_TRUE(remote_connect::status().running);
}

TEST(RemoteConnectService, PeerCatalogueRejectsDuplicateAddressesAndUnknownBoundPeers) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  const auto before = load_settings(false);
  ASSERT_TRUE(before);

  EXPECT_EQ(remote_connect::set_peer_configuration({ "one.example:11010", "ONE.example:011010" }, { "one.example:11010" }), settings_result_e::invalid);
  EXPECT_EQ(remote_connect::set_peer_configuration({ "示例.中国:11010", "udp://xn--fsq092h.xn--fiqs8s:11010" }, { "示例.中国:11010" }), settings_result_e::invalid);
  EXPECT_EQ(remote_connect::set_peer_configuration({ "one.example:11010" }, { "two.example:11010" }), settings_result_e::invalid);
  EXPECT_EQ(load_settings(false), before);
}

TEST(RemoteConnectService, UnicodePeerNamesAndAddressesAreSavedCanonically) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);

  ASSERT_EQ(remote_connect::set_peer_configuration(
              { "示例.中国:11010", "tcp://示例.中国:11010" },
              { { "udp://xn--fsq092h.xn--fiqs8s:11010", "家中节点" } },
              { "udp://xn--fsq092h.xn--fiqs8s:11010", "tcp://xn--fsq092h.xn--fiqs8s:11010" }), settings_result_e::applied);

  EXPECT_EQ(remote_connect::status().saved_peers, (std::vector<std::string> {
    "udp://xn--fsq092h.xn--fiqs8s:11010", "tcp://xn--fsq092h.xn--fiqs8s:11010",
  }));
  EXPECT_EQ(remote_connect::status().peer_names.at("udp://xn--fsq092h.xn--fiqs8s:11010"), "家中节点");
  EXPECT_EQ(remote_connect::status().custom_peers, remote_connect::status().saved_peers);
}

TEST(RemoteConnectService, NodeNamesAreUniqueCaseInsensitivelyAndLimitedToFortyEightCharacters) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);

  const std::vector<std::string> peers { "one.example:11010", "two.example:11010" };
  EXPECT_EQ(remote_connect::set_peer_configuration(peers,
              { { "udp://one.example:11010", "Home" }, { "udp://two.example:11010", "home" } }, {}), settings_result_e::invalid);
  EXPECT_EQ(remote_connect::set_peer_configuration(peers,
              { { "udp://one.example:11010", std::string(49, 'a') } }, {}), settings_result_e::invalid);
  std::string maximum_name;
  for (int index = 0; index < 48; ++index) maximum_name += "中";
  ASSERT_EQ(remote_connect::set_peer_configuration(peers,
              { { "udp://one.example:11010", maximum_name } }, {}), settings_result_e::applied);
  EXPECT_EQ(remote_connect::status().peer_names.at("udp://one.example:11010"), maximum_name);
}

TEST(RemoteConnectService, ClearingCustomPeerDisablesAndPersistsRemoteAccess) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  ASSERT_EQ(remote_connect::set_custom_peer("udp://public.example:11010"), settings_result_e::applied);
  ASSERT_TRUE(remote_connect::status().running);

  ASSERT_EQ(remote_connect::set_custom_peer(""), settings_result_e::applied);

  const auto saved = load_settings(false);
  ASSERT_TRUE(saved);
  EXPECT_TRUE(saved->custom_peer.empty());
  EXPECT_FALSE(saved->easytier_enabled);
  EXPECT_FALSE(remote_connect::status().enabled);
  EXPECT_FALSE(remote_connect::status().running);
}


TEST(RemoteConnectService, MissingWebUiCredentialsStopsAndPreventsRemoteAccess) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({ device("phone", 0x11, 0x43) })));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  ASSERT_TRUE(remote_connect::status().running);

  config::sunshine.username.clear();
  EXPECT_FALSE(remote_connect::status().credentials_configured);
  config::sunshine.password.clear();
  EXPECT_EQ(set_enabled(true), settings_result_e::credentials_required);
  EXPECT_EQ(set_device_enabled("phone", false), settings_result_e::credentials_required);
  const auto saved = load_settings(false);
  ASSERT_TRUE(saved);
  EXPECT_EQ(saved->disabled_clients, std::vector<std::string> { "phone" });
  EXPECT_EQ(reload_settings(), settings_result_e::credentials_required);
  EXPECT_FALSE(remote_connect::enabled());
  EXPECT_FALSE(remote_connect::status().running);
  EXPECT_EQ(runtime_start_calls.load(), 1);

  config::sunshine.username = "test-user";
  EXPECT_FALSE(remote_connect::status().credentials_configured);
  config::sunshine.password = "test-password";
  EXPECT_TRUE(remote_connect::status().credentials_configured);
  EXPECT_EQ(reload_settings(), settings_result_e::applied);
  EXPECT_TRUE(remote_connect::status().running);
  EXPECT_EQ(runtime_start_calls.load(), 2);
}

TEST(RemoteConnectService, RejectedEnableDoesNotStartTheHostOnALaterDeviceOrPeerEdit) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({ device("phone", 0x11, 0x43) })));
  auto saved = *load_settings(false);
  saved.easytier_enabled = false;
  ASSERT_TRUE(save_settings(saved));
  config::sunshine.username.clear();
  config::sunshine.password.clear();
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  ASSERT_EQ(set_enabled(true), settings_result_e::credentials_required);
  EXPECT_EQ(load_settings(false), saved);
  EXPECT_FALSE(remote_connect::status().apply_pending);

  config::sunshine.username = "test-user";
  config::sunshine.password = "test-password";
  ASSERT_EQ(set_device_enabled("phone", false), settings_result_e::applied);
  EXPECT_FALSE(remote_connect::status().enabled);
  ASSERT_EQ(set_custom_peer("different.example:11010"), settings_result_e::applied);
  EXPECT_FALSE(load_settings(false)->easytier_enabled);
  EXPECT_FALSE(remote_connect::status().running);
  EXPECT_EQ(runtime_start_attempts, 0);
  ASSERT_EQ(set_enabled(true), settings_result_e::applied);
  EXPECT_TRUE(remote_connect::status().running);
}

TEST(RemoteConnectService, RejectedEnablePreservesAPendingStop) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({ device("phone", 0x11, 0x43) })));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  runtime_stop_allowed = false;
  EXPECT_EQ(set_enabled(false), settings_result_e::retry_pending);
  config::sunshine.password.clear();
  EXPECT_EQ(set_enabled(true), settings_result_e::credentials_required);
  runtime_stop_allowed = true;
  EXPECT_TRUE(remote_connect::status().apply_pending);
  EXPECT_FALSE(remote_connect::status().enabled);

  config::sunshine.password = "test-password";
  ASSERT_EQ(set_device_enabled("phone", false), settings_result_e::applied);
  EXPECT_FALSE(remote_connect::status().apply_pending);
  EXPECT_FALSE(remote_connect::status().running);
  EXPECT_FALSE(load_settings(false)->easytier_enabled);
  EXPECT_EQ(runtime_start_calls.load(), 1);
}

TEST(RemoteConnectService, ResetNetworkRotatesCredentialsAndRevokesDevices) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({ device("phone", 0x11, 0x43) })));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  ASSERT_EQ(last_started_network_name, "remote-network");
  ASSERT_EQ(start_keys().back().size(), 1U);

  ASSERT_EQ(reset_network(), settings_result_e::applied);

  EXPECT_NE(last_started_network_name, "remote-network");
  EXPECT_TRUE(valid_generated_network_name(last_started_network_name));
  EXPECT_TRUE(start_keys().back().empty());
  EXPECT_TRUE(device_record_store::load(device_record_path()).record.active.empty());
  const auto saved = load_settings(false);
  ASSERT_TRUE(saved);
  EXPECT_EQ(saved->network_name, last_started_network_name);
  EXPECT_NE(saved->network_secret, "remote-secret");
  EXPECT_TRUE(saved->disabled_clients.empty());
  EXPECT_TRUE(remote_connect::status().running);
}

TEST(RemoteConnectService, PerDeviceRemoteAccessCanPauseAndResumeIndependently) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  const auto both_keys = std::vector<std::string> { std::string(64, '1'), std::string(64, '2') };
  const auto tablet_key = std::vector<std::string> { both_keys.back() };
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({
                                                                 device("phone", 0x11, 0x43),
                                                                 device("tablet", 0x22, 0x65),
                                                               })));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  ASSERT_EQ(start_keys().back(), both_keys);

  const auto starts = runtime_start_calls.load();
  ASSERT_EQ(set_device_enabled("phone", false), settings_result_e::applied);
  EXPECT_EQ(runtime_start_calls.load(), starts);
  EXPECT_EQ(start_keys().back(), tablet_key);
  auto state = remote_connect::status();
  ASSERT_EQ(state.devices.size(), 2u);
  const auto is_device_enabled = [&](std::string_view uuid) {
    const auto device = std::find_if(state.devices.begin(), state.devices.end(), [&](const auto &entry) { return entry.uuid == uuid; });
    return device != state.devices.end() && device->enabled;
  };
  EXPECT_FALSE(is_device_enabled("phone"));
  EXPECT_TRUE(is_device_enabled("tablet"));
  ASSERT_TRUE(load_settings(false));
  EXPECT_EQ(load_settings(false)->disabled_clients, std::vector<std::string> { "phone" });

  ASSERT_EQ(set_device_enabled("phone", true), settings_result_e::applied);
  EXPECT_EQ(runtime_start_calls.load(), starts);
  EXPECT_EQ(start_keys().back(), both_keys);
  ASSERT_EQ(set_device_enabled("phone", false), settings_result_e::applied);
  ASSERT_EQ(set_enabled(false), settings_result_e::applied);
  ASSERT_EQ(set_device_enabled("phone", true), settings_result_e::applied);
  state = remote_connect::status();
  EXPECT_FALSE(state.enabled);
  EXPECT_FALSE(state.running);
  EXPECT_TRUE(is_device_enabled("phone"));

  ASSERT_EQ(set_enabled(true), settings_result_e::applied);
  EXPECT_EQ(start_keys().back(), both_keys);
}

TEST(RemoteConnectService, AHostThatCannotEnforcePausesMustRejectTheSettings) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({ device("phone", 0x11, 0x43) })));
  const auto path = appdata_directory / "remote-connect.json";
  auto document = nlohmann::json::parse(std::ifstream(path));
  document.at("providers").at("easytier").erase("disabled_clients");
  std::ofstream(path) << document;
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  ASSERT_EQ(set_device_enabled("phone", false), settings_result_e::applied);
  document = nlohmann::json::parse(std::ifstream(path));
  EXPECT_EQ(document.at("version"), 2);
  ASSERT_TRUE(remote_connect::stop());
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  EXPECT_TRUE(start_keys().back().empty());
  ASSERT_EQ(set_device_enabled("phone", true), settings_result_e::applied);
  EXPECT_EQ(nlohmann::json::parse(std::ifstream(path)).at("version"), 1);
  EXPECT_EQ(start_keys().back(), std::vector<std::string> { std::string(64, '1') });
  document.at("providers").at("easytier").erase("disabled_clients");
  std::ofstream(path) << document;
  EXPECT_FALSE(load_settings(false));
}

TEST(RemoteConnectService, AVersionOneFileMustNotCarryPausedDevices) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({ device("phone", 0x11, 0x43) })));
  const auto path = appdata_directory / "remote-connect.json";
  auto document = nlohmann::json::parse(std::ifstream(path));
  // A version 1 host ignores the list, so a paused device in such a file would
  // regain access after a rollback. The pause has to be written as version 2.
  document.at("providers").at("easytier")["disabled_clients"] = { "phone" };
  document.at("version") = 1;
  std::ofstream(path) << document;
  EXPECT_FALSE(load_settings(false));
  ASSERT_EQ(start_if_enabled(), settings_result_e::invalid);
  EXPECT_FALSE(remote_connect::enabled());

  document.at("version") = 2;
  std::ofstream(path) << document;
  EXPECT_EQ(load_settings(false)->disabled_clients, std::vector<std::string> { "phone" });
}

TEST(RemoteConnectService, RevokeRemoteAccessRemovesOnlyTheSelectedGrantIncludingWhenPaused) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({
    device("phone", 0x11, 0x43), device("tablet", 0x22, 0x65),
  })));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  EXPECT_FALSE(revoke_device_access("unknown"));
  ASSERT_EQ(set_device_enabled("phone", false), settings_result_e::applied);
  ASSERT_TRUE(revoke_device_access("phone"));
  EXPECT_FALSE(revoke_device_access("phone"));
  EXPECT_TRUE(load_settings(false)->disabled_clients.empty());
  ASSERT_EQ(reload_settings(), settings_result_e::applied);
  const auto state = remote_connect::status();
  ASSERT_EQ(state.devices.size(), 1u);
  EXPECT_EQ(state.devices.front().uuid, "tablet");
  EXPECT_TRUE(state.devices.front().enabled);
  EXPECT_EQ(start_keys().back(), std::vector<std::string> { std::string(64, '2') });
  ASSERT_TRUE(revoke_device_access("tablet"));
  EXPECT_TRUE(device_record_store::load(device_record_path()).record.active.empty());
  EXPECT_TRUE(remote_connect::status().grants_known);
  EXPECT_TRUE(remote_connect::status().devices.empty());
}

TEST(RemoteConnectService, RetryCompletesInterruptedRevokeOfPausedDevice) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  auto saved = load_settings(false);
  ASSERT_TRUE(saved);
  saved->easytier_enabled = false;
  saved->disabled_clients = { "phone", "tablet" };
  ASSERT_TRUE(save_settings(*saved));
  const auto previous = stable_record({ device("phone", 0x11, 0x43), device("tablet", 0x22, 0x65) });
  auto revoke = transition(action_t::prepare_revoke, previous, transaction_id_t {9});
  revoke.target_id = "phone";
  ASSERT_TRUE(device_record_store::store(device_record_path(), reduced(previous, revoke)));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);

  ASSERT_TRUE(revoke_device_access("phone"));
  EXPECT_FALSE(revoke_device_access("phone"));
  EXPECT_EQ(load_settings(false)->disabled_clients, std::vector<std::string> { "tablet" });
  const auto recovered = device_record_store::load(device_record_path()).record;
  EXPECT_EQ(recovered.phase, credential_transaction::phase_t::stable);
  EXPECT_FALSE(recovered.active.contains("phone"));
  EXPECT_TRUE(recovered.active.contains("tablet"));
}

TEST(RemoteConnectService, SwitchingAnotherDeviceDoesNotRestoreARecoveredPauseFlag) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  auto saved = load_settings(false);
  ASSERT_TRUE(saved);
  saved->easytier_enabled = false;
  saved->disabled_clients = { "phone", "tablet" };
  ASSERT_TRUE(save_settings(*saved));
  const auto previous = stable_record({ device("phone", 0x11, 0x43), device("tablet", 0x22, 0x65) });
  auto revoke = transition(action_t::prepare_revoke, previous, transaction_id_t {9});
  revoke.target_id = "phone";
  ASSERT_TRUE(device_record_store::store(device_record_path(), reduced(previous, revoke)));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);

  ASSERT_EQ(set_device_enabled("tablet", true), settings_result_e::applied);
  EXPECT_TRUE(load_settings(false)->disabled_clients.empty());
  ASSERT_EQ(reload_settings(), settings_result_e::applied);
  const auto state = remote_connect::status();
  ASSERT_EQ(state.devices.size(), 1U);
  EXPECT_EQ(state.devices.front().uuid, "tablet");
  EXPECT_TRUE(state.devices.front().enabled);
}

TEST(RemoteConnectService, FailedPreferenceCleanupKeepsTheRevokedTargetUntilRetry) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({ device("phone", 0x11, 0x43) })));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  ASSERT_EQ(set_device_enabled("phone", false), settings_result_e::applied);
  const auto path = appdata_directory / "remote-connect.json";
  const auto paused = nlohmann::json::parse(std::ifstream(path));
  std::ofstream(path) << "{";
  EXPECT_FALSE(revoke_device_access("phone"));
  const auto pending = device_record_store::load(device_record_path()).record;
  EXPECT_EQ(pending.phase, credential_transaction::phase_t::revoke_committed_closed);
  EXPECT_EQ(pending.revoke_target, "phone");
  EXPECT_TRUE(pending.active.empty());
  EXPECT_FALSE(remote_connect::status().grants_known);

  std::ofstream(path) << paused;
  ASSERT_TRUE(revoke_device_access("phone"));
  EXPECT_TRUE(load_settings(false)->disabled_clients.empty());
  const auto recovered = device_record_store::load(device_record_path()).record;
  EXPECT_EQ(recovered.phase, credential_transaction::phase_t::stable);
  EXPECT_FALSE(recovered.revoke_target);
  EXPECT_TRUE(recovered.active.empty());
  EXPECT_FALSE(revoke_device_access("phone"));
}

TEST(RemoteConnectService, UnpairDoesNotApplyOtherDevicesPendingDiskEdits) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({
    device("phone", 0x11, 0x43), device("tablet", 0x22, 0x65),
  })));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  auto edited = load_settings(false);
  ASSERT_TRUE(edited);
  edited->disabled_clients = { "phone", "tablet" };
  ASSERT_TRUE(save_settings(*edited));

  ASSERT_TRUE(revoke_lan_pairing("phone"));
  const auto state = remote_connect::status();
  ASSERT_EQ(state.devices.size(), 1u);
  EXPECT_EQ(state.devices.front().uuid, "tablet");
  EXPECT_TRUE(state.devices.front().enabled);
  EXPECT_EQ(start_keys().back(), std::vector<std::string> { std::string(64, '2') });
  EXPECT_EQ(load_settings(false)->disabled_clients, std::vector<std::string> { "tablet" });

  ASSERT_EQ(reload_settings(), settings_result_e::applied);
  EXPECT_FALSE(remote_connect::status().devices.front().enabled);
  EXPECT_TRUE(start_keys().back().empty());
  EXPECT_EQ(runtime_start_calls.load(), 1);
}

TEST(RemoteConnectService, UnpairRemovesOnlyTheRevokedDeviceFromPendingRetries) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({
    device("phone", 0x11, 0x43), device("tablet", 0x22, 0x65),
  })));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  auto edited = load_settings(false);
  ASSERT_TRUE(edited);
  edited->network_name = "pending-network";
  edited->disabled_clients = { "phone" };
  ASSERT_TRUE(save_settings(*edited));
  runtime_stop_allowed = false;
  ASSERT_EQ(reload_settings(), settings_result_e::retry_pending);
  std::jthread worker { retry_failed_settings };

  edited->disabled_clients.push_back("tablet");
  ASSERT_TRUE(save_settings(*edited));
  ASSERT_TRUE(revoke_lan_pairing("phone"));
  runtime_stop_allowed = true;
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  while (remote_connect::status().apply_pending && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(10ms);
  }
  const auto state = remote_connect::status();
  ASSERT_FALSE(state.apply_pending);
  ASSERT_EQ(state.devices.size(), 1u);
  EXPECT_TRUE(state.devices.front().enabled);
  EXPECT_EQ(last_started_network_name, "pending-network");
  EXPECT_EQ(start_keys().back(), std::vector<std::string> { std::string(64, '2') });
  EXPECT_EQ(load_settings(false)->disabled_clients, std::vector<std::string> { "tablet" });

  // Revert the unrelated file edit. A stale phone entry in the retry would
  // now trigger an extra credential reload for an unchanged set of devices.
  edited->disabled_clients.clear();
  ASSERT_TRUE(save_settings(*edited));
  const auto before = start_keys();
  ASSERT_EQ(reload_settings(), settings_result_e::applied);
  EXPECT_EQ(start_keys(), before);
}

TEST(RemoteConnectService, InvalidIdentityCannotPartiallySaveSwitchesAfterHostKeyLoss) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({ device("phone", 0x11, 0x43) })));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  ASSERT_TRUE(std::filesystem::remove(host_key_path()));
  auto edited = *load_settings(false);
  edited.network_name.clear();
  ASSERT_TRUE(save_settings(edited));
  EXPECT_EQ(set_device_enabled("phone", false), settings_result_e::invalid);
  EXPECT_EQ(set_enabled(false), settings_result_e::invalid);
  EXPECT_EQ(load_settings(false), edited);
  EXPECT_TRUE(remote_connect::status().running);
  EXPECT_EQ(start_keys().size(), 1u);
}

TEST(RemoteConnectService, DeviceToggleAppliesMatchingButUnappliedDiskEdits) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({ device("phone", 0x11, 0x43) })));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  auto edited = load_settings(false);
  ASSERT_TRUE(edited);
  edited->disabled_clients = { "phone" };
  ASSERT_TRUE(save_settings(*edited));
  ASSERT_EQ(set_device_enabled("phone", false), settings_result_e::applied);
  EXPECT_FALSE(remote_connect::status().devices.front().enabled);
  EXPECT_TRUE(start_keys().back().empty());

  edited->disabled_clients.clear();
  ASSERT_TRUE(save_settings(*edited));
  ASSERT_EQ(set_device_enabled("phone", true), settings_result_e::applied);
  EXPECT_TRUE(remote_connect::status().devices.front().enabled);
  EXPECT_EQ(start_keys().back(), std::vector<std::string> { std::string(64, '1') });
  EXPECT_EQ(runtime_start_calls.load(), 1);
}

TEST(RemoteConnectService, DeviceSwitchLeavesOtherPermissionsAndNetworkEditsUnapplied) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({ device("phone", 0x11, 0x43), device("tablet", 0x22, 0x65) })));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  ASSERT_EQ(set_device_enabled("tablet", false), settings_result_e::applied);
  auto edited = *load_settings(false);
  edited.disabled_clients.clear();
  edited.network_name = "edited-network";
  ASSERT_TRUE(save_settings(edited));

  ASSERT_EQ(set_device_enabled("phone", false), settings_result_e::applied);
  EXPECT_TRUE(start_keys().back().empty());
  EXPECT_EQ(last_started_network_name, "remote-network");
  EXPECT_EQ(runtime_start_calls.load(), 1);
  edited.disabled_clients = { "phone" };
  EXPECT_EQ(load_settings(false), edited);
  ASSERT_EQ(reload_settings(), settings_result_e::applied);
  EXPECT_EQ(last_started_network_name, "edited-network");
  EXPECT_EQ(start_keys().back(), std::vector<std::string> { std::string(64, '2') });
}

TEST(RemoteConnectService, SavingMatchingPeerAppliesAnUnappliedDiskEditOnce) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  auto edited = load_settings(false);
  ASSERT_TRUE(edited);
  edited->custom_peer = "udp://other.example:11010";
  edited->saved_peers = { edited->custom_peer };
  ASSERT_TRUE(save_settings(*edited));
  ASSERT_EQ(set_custom_peer(edited->custom_peer), settings_result_e::applied);
  EXPECT_EQ(last_started_discovery_peers, edited->saved_peers);
  EXPECT_EQ(remote_connect::status().custom_peer, edited->custom_peer);
  ASSERT_EQ(set_custom_peer(edited->custom_peer), settings_result_e::applied);
  EXPECT_EQ(runtime_start_calls.load(), 2);
}

TEST(RemoteConnectService, StatusRemainsReadableDuringCredentialRefreshAndStop) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({ device("phone", 0x11, 0x43) })));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);

  const auto check_during = [](runtime_wait_t *&hook, auto change) {
    runtime_wait_t wait;
    hook = &wait;
    auto writer = std::async(std::launch::async, change);
    const auto entered = wait.entered.get_future().wait_for(5s);
    if (entered == std::future_status::ready) {
      // These calls must complete before the writer can finish.
      const auto state = remote_connect::status();
      EXPECT_TRUE(state.apply_pending);
      EXPECT_FALSE(state.runtime_state_known);
      EXPECT_FALSE(state.running);
      EXPECT_EQ(state.custom_peer, "udp://discovery.example:11010");
      EXPECT_EQ(state.devices.size(), 1u);
      EXPECT_TRUE(remote_connect::enabled());
      EXPECT_FALSE(active_connector_target());
      EXPECT_FALSE(pending_lan_approval("phone"));
      check_runtime_at(std::chrono::steady_clock::now());
    }
    wait.resume.set_value();
    writer.wait();
    hook = nullptr;
    EXPECT_EQ(entered, std::future_status::ready);
    EXPECT_EQ(writer.get(), settings_result_e::applied);
  };

  check_during(refresh_wait, [] { return set_device_enabled("phone", false); });
  const auto paused = remote_connect::status();
  EXPECT_TRUE(paused.running);
  EXPECT_FALSE(paused.apply_pending);
  ASSERT_EQ(paused.devices.size(), 1u);
  EXPECT_FALSE(paused.devices.front().enabled);
  EXPECT_TRUE(start_keys().back().empty());

  check_during(stop_wait, [] { return set_enabled(false); });
  const auto stopped = remote_connect::status();
  EXPECT_TRUE(stopped.runtime_state_known);
  EXPECT_FALSE(stopped.apply_pending);
  EXPECT_FALSE(stopped.running);
  EXPECT_FALSE(remote_connect::enabled());
}

TEST(RemoteConnectService, PendingHotSwitchReportsDesiredPermissionsUntilRestartCompletes) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({ device("phone", 0x11, 0x43) })));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);

  runtime_refresh_allowed = false;
  runtime_stop_allowed = false;
  EXPECT_EQ(set_device_enabled("phone", false), settings_result_e::retry_pending);
  EXPECT_EQ(set_device_enabled("phone", false), settings_result_e::retry_pending);
  auto state = remote_connect::status();
  EXPECT_TRUE(state.enabled);
  EXPECT_TRUE(state.running);
  EXPECT_TRUE(state.apply_pending);
  EXPECT_TRUE(state.runtime_state_known);
  ASSERT_EQ(state.devices.size(), 1u);
  EXPECT_FALSE(state.devices.front().enabled);

  EXPECT_EQ(set_enabled(false), settings_result_e::retry_pending);
  state = remote_connect::status();
  EXPECT_FALSE(state.enabled);
  EXPECT_TRUE(state.running);
  EXPECT_TRUE(state.apply_pending);
  EXPECT_FALSE(state.devices.front().enabled);

  runtime_stop_allowed = true;
  EXPECT_EQ(reload_settings(), settings_result_e::applied);
  state = remote_connect::status();
  EXPECT_FALSE(state.enabled);
  EXPECT_FALSE(state.running);
  EXPECT_FALSE(state.apply_pending);
  EXPECT_TRUE(state.runtime_state_known);
}

TEST(RemoteConnectService, RetryWorkerAppliesAcceptedSwitchAfterStopRecovers) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({ device("phone", 0x11, 0x43) })));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);

  runtime_stop_allowed = false;
  EXPECT_EQ(set_enabled(false), settings_result_e::retry_pending);
  std::jthread worker { retry_failed_settings };
  runtime_stop_allowed = true;

  const auto deadline = std::chrono::steady_clock::now() + 5s;
  while (remote_connect::status().apply_pending && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(10ms);
  }

  const auto state = remote_connect::status();
  EXPECT_FALSE(state.apply_pending);
  EXPECT_FALSE(state.enabled);
  EXPECT_FALSE(state.running);
}

TEST(RemoteConnectService, OlderSettingsWithoutDisabledClientsRemainReadable) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  const auto path = appdata_directory / "remote-connect.json";
  auto document = nlohmann::json::parse(std::ifstream(path));
  document.at("providers").at("easytier").erase("disabled_clients");
  std::ofstream(path) << document;

  const auto settings = load_settings(false);
  ASSERT_TRUE(settings);
  EXPECT_TRUE(settings->disabled_clients.empty());
}

TEST(RemoteConnectService, FreshInstallWritesExplicitDisabledSwitch) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(std::filesystem::remove(appdata_directory / "remote-connect.json"));
  start_if_enabled();
  EXPECT_FALSE(remote_connect::enabled());
  EXPECT_EQ(runtime_start_calls.load(), 0);
  const auto doc = nlohmann::json::parse(std::ifstream(appdata_directory / "remote-connect.json"));
  EXPECT_EQ(doc.at("version"), 1);
  EXPECT_EQ(doc.at("providers").at("easytier").at("enabled"), false);
}

TEST(RemoteConnectService, MissingRuntimeDoesNotCreateHostKeyOrConfiguration) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  auto fixture = *load_settings(false);
  fixture.network_name.clear();
  ASSERT_TRUE(save_settings(fixture));
  runtime_available = false;
  start_if_enabled();
  EXPECT_EQ(runtime_start_calls.load(), 0);
  EXPECT_FALSE(std::filesystem::exists(host_key_path()));
  ASSERT_TRUE(load_settings(false));
  EXPECT_TRUE(load_settings(false)->network_name.empty());
}

TEST(RemoteConnectService, FreshConfigurationPersistsOnlySettingsUsedByTheCore) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  auto fixture = *load_settings(false);
  fixture.virtual_ip.clear();
  fixture.network_name.clear();
  fixture.network_secret.clear();
  fixture.peer.clear();
  ASSERT_TRUE(save_settings(fixture));
  start_if_enabled();
  ASSERT_EQ(runtime_start_calls.load(), 1);

  auto saved = load_settings(false);
  ASSERT_TRUE(saved);
  EXPECT_TRUE(valid_generated_network_name(saved->network_name));
  EXPECT_EQ(saved->network_secret.size(), 64u);
}

TEST(RemoteConnectService, DisabledWithoutRemoteRecordAllowsUnpairWithoutRuntime) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  auto fixture = *load_settings(false);
  fixture.easytier_enabled = false;
  ASSERT_TRUE(save_settings(fixture));
  runtime_available = false;
  EXPECT_TRUE(revoke_lan_pairing("phone"));
  EXPECT_TRUE(revoke_all_lan_pairings());
  EXPECT_EQ(runtime_start_calls.load(), 0);
  EXPECT_FALSE(std::filesystem::exists(device_record_path()));
}

TEST(RemoteConnectService, DisabledWithStoredGrantStillRevokesIt) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  auto fixture = *load_settings(false);
  fixture.easytier_enabled = false;
  ASSERT_TRUE(save_settings(fixture));
  runtime_available = false;
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({device("phone", 0x11, 0x43)})));
  ASSERT_TRUE(revoke_lan_pairing("phone"));
  const auto stored = device_record_store::load(device_record_path());
  EXPECT_TRUE(stored.record.active.empty());
  EXPECT_EQ(runtime_start_calls.load(), 0);
}

TEST(RemoteConnectService, InvalidRemoteRecordAllowsLanToggleButCannotConfirmWithdrawal) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  std::ofstream(device_record_path()) << "invalid record";
  start_if_enabled();
  EXPECT_EQ(start_keys().size(), 0u);

  EXPECT_EQ(set_lan_pairing_enabled("phone", false), pairing_update_e::success);
  EXPECT_FALSE(nvhttp::is_client_enabled("phone"));
  EXPECT_EQ(set_lan_pairing_enabled("phone", true), pairing_update_e::success);
  EXPECT_TRUE(nvhttp::is_client_enabled("phone"));
  EXPECT_FALSE(revoke_lan_pairing("phone"));
  EXPECT_FALSE(revoke_all_lan_pairings());
  EXPECT_EQ(runtime_start_calls.load(), 0);

  std::string saved;
  std::ifstream raw_record(device_record_path());
  std::getline(raw_record, saved);
  EXPECT_EQ(saved, "invalid record");
}

TEST(RemoteConnectService, PauseSurvivesRestartAndResumeRestoresOnlyCurrentPairing) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  const auto phone = device("phone", 0x11, 0x43);
  const auto tablet = device("tablet", 0x22, 0x65);
  const std::vector<std::string> both_keys {std::string(64, '1'), std::string(64, '2')};
  const std::vector<std::string> tablet_key {both_keys.back()};
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({phone, tablet})));
  start_if_enabled();
  ASSERT_FALSE(start_keys().empty());
  EXPECT_EQ(start_keys().back(), both_keys);

  ASSERT_EQ(set_lan_pairing_enabled("phone", false), pairing_update_e::success);
  EXPECT_FALSE(nvhttp::is_client_enabled("phone"));
  EXPECT_EQ(start_keys().back(), tablet_key);
  const auto paused = device_record_store::load(device_record_path());
  EXPECT_EQ(paused.record.active.at("phone"), phone);

  auto before_restart = start_keys().size();
  ASSERT_TRUE(remote_connect::stop());
  start_if_enabled();
  ASSERT_EQ(start_keys().size(), before_restart + 1);
  EXPECT_EQ(start_keys().back(), tablet_key);

  ASSERT_EQ(set_lan_pairing_enabled("phone", true), pairing_update_e::success);
  EXPECT_EQ(start_keys().back(), both_keys);

  ASSERT_TRUE(revoke_lan_pairing("phone"));
  EXPECT_EQ(start_keys().back(), tablet_key);
  ASSERT_EQ(set_lan_pairing_enabled("phone", false), pairing_update_e::success);
  ASSERT_EQ(set_lan_pairing_enabled("phone", true), pairing_update_e::success);
  EXPECT_EQ(start_keys().back(), tablet_key);
  const auto revoked = device_record_store::load(device_record_path());
  EXPECT_FALSE(revoked.record.active.contains("phone"));
}

TEST(RemoteConnectService, DeviceAuthorizationChangesRefreshCredentialsWithoutRestartingCore) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  const std::vector<std::string> both_keys {std::string(64, '1'), std::string(64, '2')};
  const std::vector<std::string> tablet_key {both_keys.back()};
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({
    device("phone", 0x11, 0x43), device("tablet", 0x22, 0x65),
  })));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  const auto starts = runtime_start_calls.load();
  const auto updates = start_keys().size();

  ASSERT_EQ(set_lan_pairing_enabled("phone", false), pairing_update_e::success);
  EXPECT_EQ(runtime_start_calls.load(), starts);
  ASSERT_EQ(start_keys().size(), updates + 1);
  EXPECT_EQ(start_keys().back(), tablet_key);

  ASSERT_EQ(set_lan_pairing_enabled("phone", true), pairing_update_e::success);
  EXPECT_EQ(runtime_start_calls.load(), starts);
  ASSERT_EQ(start_keys().size(), updates + 2);
  EXPECT_EQ(start_keys().back(), both_keys);

  ASSERT_TRUE(revoke_lan_pairing("phone"));
  EXPECT_EQ(runtime_start_calls.load(), starts);
  ASSERT_EQ(start_keys().size(), updates + 3);
  EXPECT_EQ(start_keys().back(), tablet_key);
}

TEST(RemoteConnectService, LanOnlyPairingChangesLeaveTheRemoteRuntimeAlone) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({device("tablet", 0x22, 0x65)})));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  const auto original = start_keys();
  ASSERT_EQ(set_lan_pairing_enabled("phone", false), pairing_update_e::success);
  EXPECT_FALSE(nvhttp::is_client_enabled("phone"));
  runtime_refresh_allowed = false;
  ASSERT_EQ(set_lan_pairing_enabled("phone", true), pairing_update_e::success);
  EXPECT_TRUE(nvhttp::is_client_enabled("phone"));
  EXPECT_EQ(start_keys(), original);
  EXPECT_EQ(runtime_start_attempts, 1);
}

TEST(RemoteConnectService, ConfirmedRevocationAllowsUnpairEvenWhenRestartFails) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({
    device("phone", 0x11, 0x43), device("tablet", 0x22, 0x65),
  })));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  runtime_refresh_allowed = false;
  runtime_start_failures = 1;

  ASSERT_TRUE(revoke_lan_pairing("phone"));
  EXPECT_FALSE(remote_connect::status().running);
  const auto stored = device_record_store::load(device_record_path());
  ASSERT_EQ(stored.status, device_record_store::load_status_e::loaded);
  EXPECT_EQ(stored.record.phase, credential_transaction::phase_t::stable);
  EXPECT_FALSE(stored.record.active.contains("phone"));
  const auto now = std::chrono::steady_clock::now();
  check_runtime_at(now);
  check_runtime_at(now + 2s);
  EXPECT_TRUE(remote_connect::status().running);
  EXPECT_EQ(start_keys().back(), std::vector<std::string> { std::string(64, '2') });
}

TEST(RemoteConnectService, RevokeAllRestartsOnlyAfterEveryGrantIsRemoved) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({
    device("phone", 0x11, 0x43), device("tablet", 0x22, 0x65),
  })));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  runtime_refresh_allowed = false;
  ASSERT_TRUE(revoke_all_lan_pairings());
  EXPECT_EQ(runtime_start_attempts, 2);
  EXPECT_TRUE(start_keys().back().empty());
  EXPECT_TRUE(device_record_store::load(device_record_path()).record.active.empty());
}

TEST(RemoteConnectService, UnacknowledgedRevocationRestartsOnceWithOnlyRemainingKeys) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({
    device("phone", 0x11, 0x43), device("tablet", 0x22, 0x65),
  })));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  runtime_refresh_allowed = false;

  ASSERT_TRUE(revoke_lan_pairing("phone"));
  EXPECT_EQ(runtime_start_calls.load(), 2);
  ASSERT_EQ(start_keys().size(), 2U);
  EXPECT_EQ(start_keys().back(), std::vector<std::string> { std::string(64, '2') });
  EXPECT_FALSE(device_record_store::load(device_record_path()).record.active.contains("phone"));
}

TEST(RemoteConnectService, StartupExcludesGrantsWithoutTheExactEnabledPairing) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  nvhttp::paired_certificates.at("phone").fill(0x38);
  nvhttp::paired_certificates.erase("tablet");
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({
    device("phone", 0x11, 0x43), device("tablet", 0x22, 0x65),
  })));
  start_if_enabled();
  ASSERT_EQ(start_keys().size(), 1u);
  EXPECT_TRUE(start_keys().back().empty());
}

TEST(RemoteConnectService, PauseUsesCredentialRefreshWithoutStoppingTheProcess) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({device("phone", 0x11, 0x43)})));
  start_if_enabled();
  ASSERT_EQ(start_keys().size(), 1u);
  runtime_stop_allowed = false;
  EXPECT_EQ(set_lan_pairing_enabled("phone", false), pairing_update_e::success);
  EXPECT_FALSE(nvhttp::is_client_enabled("phone"));
  EXPECT_EQ(start_keys().size(), 2u);
  runtime_stop_allowed = true;
}

TEST(RemoteConnectService, UnconfirmedKeyWithdrawalDoesNotDisableThePairing) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({ device("phone", 0x11, 0x43) })));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  runtime_refresh_allowed = false;
  runtime_stop_allowed = false;
  EXPECT_EQ(set_lan_pairing_enabled("phone", false), pairing_update_e::close_failed);
  EXPECT_TRUE(nvhttp::is_client_enabled("phone"));
  EXPECT_EQ(start_keys().size(), 1u);
  runtime_stop_allowed = true;
  EXPECT_EQ(set_lan_pairing_enabled("phone", false), pairing_update_e::success);
  EXPECT_FALSE(nvhttp::is_client_enabled("phone"));
  EXPECT_TRUE(start_keys().back().empty());
}

TEST(RemoteConnectService, FailedPairingWritePreservesCurrentAuthorization) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({device("phone", 0x11, 0x43)})));
  start_if_enabled();
  ASSERT_EQ(start_keys().size(), 1u);
  nvhttp::save_pairing_allowed = false;
  EXPECT_EQ(set_lan_pairing_enabled("phone", false), pairing_update_e::update_failed);
  EXPECT_TRUE(nvhttp::is_client_enabled("phone"));
  const auto history = start_keys();
  ASSERT_EQ(history.size(), 3u);
  EXPECT_TRUE(history[1].empty());
  EXPECT_EQ(history.back(), history.front());
  EXPECT_EQ(runtime_start_calls.load(), 1);
}

TEST(RemoteConnectService, PairingUpdateUsesHotRefreshWithoutRestartingTheCore) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  const std::vector<std::string> tablet_key {std::string(64, '2')};
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({
    device("phone", 0x11, 0x43), device("tablet", 0x22, 0x65),
  })));
  start_if_enabled();
  ASSERT_EQ(start_keys().size(), 1u);
  runtime_start_failures = 1;
  EXPECT_EQ(set_lan_pairing_enabled("phone", false), pairing_update_e::success);
  EXPECT_FALSE(nvhttp::is_client_enabled("phone"));
  ASSERT_EQ(start_keys().size(), 2u);
  EXPECT_EQ(start_keys().back(), tablet_key);

  nvhttp::save_pairing_allowed = false;
  EXPECT_EQ(set_lan_pairing_enabled("phone", false), pairing_update_e::success);
  ASSERT_EQ(start_keys().size(), 2u);
  EXPECT_EQ(start_keys().back(), tablet_key);
}

TEST(RemoteConnectService, UnchangedPermissionRestoresCoreThatExitsAfterLaunch) {
  const metric_counts_t counts;
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  const auto phone = device("phone", 0x11, 0x43);
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({phone})));
  runtime_exits_after_start = true;
  start_if_enabled();
  ASSERT_EQ(runtime_start_calls.load(), 1);

  runtime_start_failures = 1;
  EXPECT_EQ(set_lan_pairing_enabled("phone", true), pairing_update_e::restore_failed);
  EXPECT_EQ(runtime_start_calls.load(), 1);
  EXPECT_EQ(set_lan_pairing_enabled("phone", true), pairing_update_e::success);
  ASSERT_EQ(start_keys().size(), 2u);
  EXPECT_EQ(start_keys().front(), start_keys().back());
  EXPECT_EQ(set_lan_pairing_enabled("phone", true), pairing_update_e::success);
  EXPECT_EQ(runtime_start_calls.load(), 2);

  EXPECT_EQ(counts[action::core_start], 1);
  EXPECT_EQ(counts[action::core_exit], 1);
  EXPECT_EQ(counts[action::core_recovery], 2);
  ASSERT_TRUE(remote_connect::stop());
  EXPECT_EQ(set_lan_pairing_enabled("phone", true), pairing_update_e::success);
  EXPECT_EQ(runtime_start_calls.load(), 2);
}

TEST(RemoteConnectService, SupervisorRestoresCoreWithoutDuplicatingItOnStartupRequest) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({device("phone", 0x11, 0x43)})));
  runtime_exits_after_start = true;
  start_if_enabled();
  const auto now = std::chrono::steady_clock::now();

  check_runtime_at(now);
  check_runtime_at(now + 1s);
  EXPECT_EQ(runtime_start_attempts, 1);
  check_runtime_at(now + 2s);
  ASSERT_EQ(runtime_start_attempts, 2);
  ASSERT_EQ(start_keys().size(), 2u);
  EXPECT_EQ(start_keys().front(), start_keys().back());

  start_if_enabled();
  check_runtime_at(now + 3s);
  check_runtime_at(now + 65s);
  EXPECT_EQ(runtime_start_attempts, 2);
}

TEST(RemoteConnectService, SupervisorBacksOffAndReloadsPairingsBeforeRecovery) {
  const metric_counts_t counts;
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  const auto phone = device("phone", 0x11, 0x43);
  const auto tablet = device("tablet", 0x22, 0x65);
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({phone, tablet})));
  runtime_exits_after_start = true;
  start_if_enabled();
  const auto now = std::chrono::steady_clock::now();
  check_runtime_at(now);

  runtime_start_failures = 1;
  failed_start_duration = 3s;
  check_runtime_at(now + 2s);
  ASSERT_EQ(runtime_start_attempts, 2);
  ASSERT_TRUE(revoke_lan_pairing("phone"));
  EXPECT_EQ(runtime_start_attempts, 2);
  check_runtime_at(now + 8s);
  EXPECT_EQ(runtime_start_attempts, 2);
  check_runtime_at(now + 9s);
  ASSERT_EQ(runtime_start_attempts, 3);
  EXPECT_EQ(counts[action::core_exit], 1);
  EXPECT_EQ(counts[action::core_recovery], 2);
  EXPECT_EQ(counts[action::core_start], 1);
  ASSERT_EQ(start_keys().size(), 2u);
  EXPECT_EQ(start_keys().back(), std::vector<std::string> {std::string(64, '2')});
}

TEST(RemoteConnectService, SupervisorDoesNotRestartAfterStopOrAnUnknownProcessState) {
  configure_remote_connect();
  start_if_enabled();
  const auto now = std::chrono::steady_clock::now();
  runtime_query_fails = true;
  check_runtime_at(now);
  EXPECT_FALSE(remote_connect::status().runtime_state_known);
  check_runtime_at(now + 10s);
  EXPECT_EQ(runtime_start_attempts, 1);
  runtime_query_fails = false;

  ASSERT_TRUE(remote_connect::stop());
  runtime_exits_after_start = true;
  start_if_enabled();
  check_runtime_at(now + 11s);
  ASSERT_TRUE(remote_connect::stop());
  check_runtime_at(now + 20s);
  EXPECT_EQ(runtime_start_attempts, 2);
}

TEST(RemoteConnectService, SupervisorWaitsForPreviousJobToStop) {
  configure_remote_connect();
  runtime_exits_after_start = true;
  start_if_enabled();
  const auto now = std::chrono::steady_clock::now();
  check_runtime_at(now);

  runtime_stop_allowed = false;
  check_runtime_at(now + 2s);
  EXPECT_EQ(runtime_start_attempts, 1);
  runtime_stop_allowed = true;
  check_runtime_at(now + 5s);
  EXPECT_EQ(runtime_start_attempts, 1);
  check_runtime_at(now + 6s);
  EXPECT_EQ(runtime_start_attempts, 2);
}

TEST(RemoteConnectService, UnknownRunningStatusStillRestoresAConfirmedStop) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({device("phone", 0x11, 0x43)})));
  start_if_enabled();
  ASSERT_EQ(start_keys().size(), 1u);
  runtime_query_fails = true;
  EXPECT_EQ(set_lan_pairing_enabled("phone", false), pairing_update_e::success);
  ASSERT_EQ(start_keys().size(), 2u);
  EXPECT_TRUE(start_keys().back().empty());
  runtime_query_fails = false;

  ASSERT_TRUE(remote_connect::stop());
  EXPECT_EQ(set_lan_pairing_enabled("phone", true), pairing_update_e::success);
  EXPECT_EQ(start_keys().size(), 2u);
}

TEST(RemoteConnectService, RevocationFailsWhenProcessCannotBeConfirmedStopped) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({device("phone", 0x11, 0x43)})));
  auto saved_settings = load_settings(false);
  ASSERT_TRUE(saved_settings);
  saved_settings->disabled_clients.emplace_back("phone");
  ASSERT_TRUE(save_settings(*saved_settings));
  start_if_enabled();
  ASSERT_GT(runtime_start_calls.load(), 0);
  runtime_query_fails = true;
  runtime_stop_allowed = false;
  EXPECT_FALSE(revoke_lan_pairing("phone"));
  EXPECT_FALSE(revoke_lan_pairing("phone"));
  EXPECT_FALSE(revoke_all_lan_pairings());
  EXPECT_TRUE(device_record_store::load(device_record_path()).record.active.contains("phone"));
  // A failed close can never acknowledge unpairing. Reset the fake so the
  // next test's setup can close its simulated core.
  runtime_query_fails = false;
  runtime_stop_allowed = true;
  EXPECT_TRUE(revoke_lan_pairing("phone"));
  EXPECT_TRUE(start_keys().back().empty());
  const auto updated_settings = load_settings(false);
  ASSERT_TRUE(updated_settings);
  EXPECT_TRUE(updated_settings->disabled_clients.empty());
}

TEST(RemoteConnectService, PollingDuringUnconfirmedRevocationDoesNotRestartTheCore) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({ device("phone", 0x11, 0x43) })));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  runtime_refresh_allowed = false;
  runtime_stop_allowed = false;
  EXPECT_FALSE(revoke_lan_pairing("phone"));
  runtime_stop_allowed = true;

  // The withdrawal is already on disk. Only the recovery worker should
  // finish the interrupted transaction and replace the old runtime.
  const auto pending = remote_connect::status();
  EXPECT_TRUE(pending.apply_pending);
  EXPECT_TRUE(pending.running);
  EXPECT_TRUE(pending.devices.empty());
  EXPECT_EQ(device_record_store::load(device_record_path()).record.phase, credential_transaction::phase_t::revoke_pending);

  const auto now = std::chrono::steady_clock::now();
  check_runtime_at(now);
  check_runtime_at(now + 2s);
  const auto restored = remote_connect::status();
  EXPECT_FALSE(restored.apply_pending);
  EXPECT_TRUE(restored.running);
  EXPECT_TRUE(restored.devices.empty());
  EXPECT_TRUE(start_keys().back().empty());
}

TEST(RemoteConnectService, InvalidStartupSettingsStillListTheStoredGrants) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({ device("phone", 0x11, 0x43) })));
  // Earlier tests leave enabled settings behind, and the startup snapshot
  // falls back to them. Establish the disabled baseline through the API.
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  ASSERT_EQ(remote_connect::set_enabled(false), settings_result_e::applied);
  std::ofstream(appdata_directory / "remote-connect.json") << "{";
  const auto previous_starts = runtime_start_calls.load();
  const auto before = device_record_store::load(device_record_path());
  ASSERT_EQ(before.status, device_record_store::load_status_e::loaded);
  ASSERT_TRUE(remote_connect::stop());

  EXPECT_EQ(start_if_enabled(), settings_result_e::invalid);
  const auto state = remote_connect::status();
  EXPECT_FALSE(state.enabled);
  EXPECT_FALSE(state.running);
  ASSERT_EQ(state.devices.size(), 1u);
  EXPECT_EQ(state.devices.front().uuid, "phone");
  EXPECT_TRUE(state.devices.front().enabled);
  EXPECT_EQ(runtime_start_calls.load(), previous_starts);
  // Listing must not adopt the record or start recovery for it.
  const auto after = device_record_store::load(device_record_path());
  ASSERT_EQ(after.status, device_record_store::load_status_e::loaded);
  EXPECT_EQ(after.record.revision, before.record.revision);
  EXPECT_EQ(after.record.phase, before.record.phase);
  EXPECT_EQ(after.record.active, before.record.active);
  EXPECT_EQ(after.record.candidate, before.record.candidate);
  EXPECT_EQ(after.record.revoke_target, before.record.revoke_target);
}

TEST(RemoteConnectService, UnconfirmedStopAfterInvalidStartupIsRetriedByTheSupervisor) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  ASSERT_EQ(remote_connect::set_enabled(false), settings_result_e::applied);
  std::ofstream(appdata_directory / "remote-connect.json") << "{";
  ASSERT_TRUE(remote_connect::stop());
  // The previous instance's core is still running and its exit is not confirmed.
  runtime_stop_allowed = false;
  EXPECT_EQ(start_if_enabled(), settings_result_e::invalid);
  EXPECT_TRUE(remote_connect::status().apply_pending);

  const auto now = std::chrono::steady_clock::now();
  check_runtime_at(now);
  check_runtime_at(now + 1s);
  EXPECT_TRUE(remote_connect::status().apply_pending);

  runtime_stop_allowed = true;
  check_runtime_at(now + 2s);
  EXPECT_FALSE(remote_connect::status().apply_pending);
  EXPECT_FALSE(remote_connect::enabled());
}

TEST(RemoteConnectService, IncompleteRevocationRechecksCoreExitWhenGrantIsGone) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  const auto phone = device("phone", 0x11, 0x43);
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({phone})));
  start_if_enabled();
  ASSERT_EQ(start_keys().size(), 1u);

  // This is a durable snapshot from the old ordering, which moved the
  // grant to revoked before anybody confirmed that the old core stopped.
  auto previous = stable_record({phone});
  auto revoke = transition(action_t::prepare_revoke, previous, transaction_id_t {9});
  revoke.target_id = "phone";
  const auto pending = reduced(previous, revoke);
  appdata_directory = previous_directory / "pending-revocation" / "remote_connect";
  std::filesystem::create_directories(appdata_directory);
  ASSERT_TRUE(device_record_store::store(device_record_path(), pending));

  runtime_stop_allowed = false;
  EXPECT_FALSE(revoke_lan_pairing("phone"));
  EXPECT_FALSE(revoke_all_lan_pairings());
  EXPECT_EQ(device_record_store::load(device_record_path()).record.phase, credential_transaction::phase_t::revoke_pending);
  runtime_stop_allowed = true;

  EXPECT_TRUE(revoke_all_lan_pairings());
  const auto recovered = device_record_store::load(device_record_path()).record;
  EXPECT_EQ(recovered.phase, credential_transaction::phase_t::stable);
  EXPECT_FALSE(recovered.active.contains("phone"));
  EXPECT_TRUE(start_keys().back().empty());
}

TEST(RemoteConnectService, RevocationConfirmsCoreExitWhenNoCoreIsAdopted) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({ device("phone", 0x11, 0x43) })));
  // A service core that this process failed to adopt may still run with the old
  // key set. Without a handle the state reads as stopped, so the exit has to be
  // confirmed before the revocation is committed.
  runtime_stop_allowed = false;
  EXPECT_FALSE(revoke_lan_pairing("phone"));
  auto record = device_record_store::load(device_record_path()).record;
  EXPECT_EQ(record.phase, credential_transaction::phase_t::stable);
  EXPECT_TRUE(record.active.contains("phone"));

  runtime_stop_allowed = true;
  EXPECT_TRUE(revoke_lan_pairing("phone"));
  record = device_record_store::load(device_record_path()).record;
  EXPECT_EQ(record.phase, credential_transaction::phase_t::stable);
  EXPECT_FALSE(record.active.contains("phone"));
}

TEST(RemoteConnectService, DisablingAPairingConfirmsCoreExitWhenNoCoreIsAdopted) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({ device("phone", 0x11, 0x43) })));
  // The launch failed, so this process holds no handle while a service core
  // may still run with the old key set.
  runtime_start_failures.store(1);
  ASSERT_EQ(start_if_enabled(), settings_result_e::retry_pending);
  ASSERT_EQ(runtime_start_calls.load(), 0);
  runtime_stop_allowed = false;
  EXPECT_EQ(set_lan_pairing_enabled("phone", false), pairing_update_e::close_failed);
  EXPECT_TRUE(nvhttp::is_client_enabled("phone"));

  runtime_stop_allowed = true;
  EXPECT_EQ(set_lan_pairing_enabled("phone", false), pairing_update_e::success);
  EXPECT_FALSE(nvhttp::is_client_enabled("phone"));
}

TEST(RemoteConnectService, ResetChoosesAnAddressOutsideTheConflictingSubnet) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({ device("phone", 0x11, 0x43) })));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  const auto previous = load_settings(false)->virtual_ip;
  ASSERT_FALSE(previous.empty());

  // The start error points at a reset when the subnet overlaps an active local
  // network. When every candidate overlaps one, the reset has to fail before
  // it revokes any device.
  conflicting_virtual_ip = "*";
  EXPECT_EQ(reset_network(), settings_result_e::invalid);
  EXPECT_EQ(load_settings(false)->virtual_ip, previous);
  EXPECT_TRUE(device_record_store::load(device_record_path()).record.active.contains("phone"));
  EXPECT_TRUE(remote_connect::enabled());
  EXPECT_EQ(runtime_start_calls.load(), 1);

  conflicting_virtual_ip.clear();
  EXPECT_EQ(reset_network(), settings_result_e::applied);
  EXPECT_NE(load_settings(false)->virtual_ip, previous);
}

TEST(RemoteConnectService, ResetRefusesStartupOverridesOfTheNetworkIdentity) {
  for (const auto key : { "remote_connect_virtual_ip", "remote_connect_network_name", "remote_connect_network_secret" }) {
    SCOPED_TRACE(key);
    ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
    ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({ device("phone", 0x11, 0x43) })));
    config::overrides[key] = "100.64.10.1";
    ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
    const auto original = load_settings(false);
    EXPECT_EQ(reset_network(), settings_result_e::invalid);
    EXPECT_EQ(load_settings(false), original);
    EXPECT_TRUE(device_record_store::load(device_record_path()).record.active.contains("phone"));
    EXPECT_TRUE(remote_connect::status().running);
  }
}

TEST(RemoteConnectService, ResetRejectsUnreadableOrUnwritableSettingsBeforeRevokingDevices) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({ device("phone", 0x11, 0x43) })));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  const auto path = appdata_directory / "remote-connect.json";
  auto document = nlohmann::json::parse(std::ifstream(path));
  std::ofstream(path) << "{";
  EXPECT_EQ(reset_network(), settings_result_e::invalid);
  EXPECT_TRUE(device_record_store::load(device_record_path()).record.active.contains("phone"));
  EXPECT_TRUE(remote_connect::status().running);

  // The compact input fits the size limit, but serializing the replacement
  // with indentation and the new identity exceeds it on every platform.
  document["padding"] = std::string(128 * 1024 - document.dump().size() - 32, 'x');
  std::ofstream(path, std::ios::binary) << document;
  ASSERT_TRUE(load_settings(false));
  EXPECT_EQ(reset_network(), settings_result_e::invalid);
  EXPECT_EQ(nlohmann::json::parse(std::ifstream(path)), document);
  EXPECT_TRUE(device_record_store::load(device_record_path()).record.active.contains("phone"));
  EXPECT_TRUE(remote_connect::status().running);
  EXPECT_EQ(runtime_start_calls.load(), 1);
}

TEST(RemoteConnectService, InterruptedResetCompletesBeforeStartingWithTheNewIdentity) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({ device("phone", 0x11, 0x43), device("tablet", 0x22, 0x65) })));
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  runtime_stop_allowed = false;
  EXPECT_EQ(reset_network(), settings_result_e::retry_pending);
  EXPECT_FALSE(remote_connect::enabled());
  EXPECT_FALSE(issue_lan_challenge({ "phone", nvhttp::paired_certificates.at("phone") }));
  EXPECT_EQ(set_device_enabled("phone", true), settings_result_e::unavailable);
  runtime_stop_allowed = true;
  auto committed = load_settings(false);
  ASSERT_TRUE(committed);
  ASSERT_TRUE(committed->reset_pending);
  EXPECT_NE(committed->network_name, "remote-network");
  EXPECT_EQ(device_record_store::load(device_record_path()).record.active.size(), 2u);
  ASSERT_TRUE(remote_connect::stop());
  config::overrides["remote_connect_network_name"] = "temporary-network";
  EXPECT_EQ(start_if_enabled(), settings_result_e::retry_pending);
  EXPECT_FALSE(remote_connect::status().running);
  EXPECT_EQ(load_settings(false), committed);
  EXPECT_EQ(device_record_store::load(device_record_path()).record.active.size(), 2u);
  ASSERT_TRUE(remote_connect::stop());
  config::overrides.clear();
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  committed->reset_pending = false;
  EXPECT_EQ(load_settings(false), committed);
  EXPECT_EQ(last_started_network_name, committed->network_name);
  EXPECT_TRUE(start_keys().back().empty());
  EXPECT_TRUE(device_record_store::load(device_record_path()).record.active.empty());
  EXPECT_FALSE(remote_connect::status().apply_pending);
}

TEST(RemoteConnectService, ALegacyPeerOverrideRemainsThePrimaryBinding) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  // The pre-catalogue option named the binding peer. A host started with it
  // keeps that peer as its primary binding.
  config::overrides["remote_connect_peer"] = "node.example:11010";
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  ASSERT_EQ(last_started_discovery_peers.size(), 1U);
  EXPECT_EQ(last_started_discovery_peers.front(), "udp://node.example:11010");
  EXPECT_EQ(with_startup_overrides(*load_settings(false)).custom_peer, "udp://node.example:11010");

  // The catalogue option names the binding more specifically and wins.
  config::overrides["remote_connect_custom_peer"] = "tcp://other.example:11010";
  EXPECT_EQ(with_startup_overrides(*load_settings(false)).custom_peer, "tcp://other.example:11010");
}

TEST(RemoteConnectService, ExplicitApplyRejectsIncompleteFileAndKeepsActiveSession) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  auto fixture = *load_settings(false);
  fixture.profile = "preview";
  ASSERT_TRUE(save_settings(fixture));
  start_if_enabled();
  auto original = load_settings(false);
  ASSERT_TRUE(original);
  EXPECT_EQ(original->profile, "preview");
  EXPECT_EQ(original->network_secret, "remote-secret");
  original->profile = "other-preview";
  ASSERT_TRUE(save_settings(*original));
  ASSERT_EQ(reload_settings(), settings_result_e::applied);
  EXPECT_EQ(runtime_start_calls.load(), 1);
  const auto key = started_host_key();
  ASSERT_TRUE(key);
  const auto path = appdata_directory / "remote-connect.json";
  const auto complete = nlohmann::json::parse(std::ifstream(path));
  std::ofstream(path) << "{";
  EXPECT_EQ(reload_settings(), settings_result_e::invalid);
  EXPECT_TRUE(remote_connect::enabled());
  EXPECT_EQ(runtime_start_calls.load(), 1);

  std::ofstream(path) << complete;
  original->easytier_enabled = false;
  ASSERT_TRUE(save_settings(*original));
  reload_settings();
  EXPECT_FALSE(remote_connect::enabled());
  original->easytier_enabled = true;
  original->peer = "tcp://new.example:11010";
  ASSERT_TRUE(save_settings(*original));
  reload_settings();
  reload_settings();
  EXPECT_TRUE(remote_connect::enabled());
  EXPECT_EQ(runtime_start_calls.load(), 2);
  EXPECT_EQ(started_host_key(), key);
  EXPECT_EQ(last_started_discovery_peers, std::vector<std::string> { original->custom_peer });
}

TEST(RemoteConnectService, GeneratingDefaultsDoesNotPersistCommandLineCredentials) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  auto fixture = *load_settings(false);
  fixture.virtual_ip.clear();
  ASSERT_TRUE(save_settings(fixture));
  config::overrides["remote_connect_network_secret"] = "temporary-override";
  start_if_enabled();
  ASSERT_EQ(runtime_start_calls.load(), 1);
  const auto disk = load_settings(false);
  ASSERT_TRUE(disk);
  EXPECT_FALSE(disk->virtual_ip.empty());
  EXPECT_EQ(disk->network_secret, "remote-secret");
  EXPECT_EQ(with_startup_overrides(*disk).network_secret, "temporary-override");
}

TEST(RemoteConnectService, RetryUsesAcceptedSettingsUntilExplicitApply) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  auto fixture = *load_settings(false);
  fixture.network_name.clear();
  fixture.network_secret.clear();
  ASSERT_TRUE(save_settings(fixture));
  runtime_available = false;
  ASSERT_EQ(start_if_enabled(), settings_result_e::retry_pending);
  auto edited = load_settings(false);
  ASSERT_TRUE(edited);
  ASSERT_TRUE(edited->network_name.empty());
  edited->easytier_enabled = false;
  edited->peer = "udp://edited.example:11010";
  edited->network_secret = "unapplied-test-secret";
  ASSERT_TRUE(save_settings(*edited));
  auto invalid_disk = nlohmann::json::parse(std::ifstream(appdata_directory / "remote-connect.json"));
  invalid_disk["providers"]["easytier"]["virtual_ip"] = "not-an-ip";
  std::ofstream(appdata_directory / "remote-connect.json") << invalid_disk;
  runtime_available = true;
  std::jthread worker { retry_failed_settings };
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!runtime_start_calls.load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(runtime_start_calls.load(), 1);
  EXPECT_TRUE(remote_connect::enabled());
  EXPECT_EQ(last_started_discovery_peers, std::vector<std::string> { fixture.custom_peer });
  EXPECT_EQ(reload_settings(), settings_result_e::invalid);
  EXPECT_TRUE(remote_connect::enabled());
  const auto path = appdata_directory / "remote-connect.json";
  auto disk = nlohmann::json::parse(std::ifstream(path));
  auto &provider = disk.at("providers").at("easytier");
  EXPECT_EQ(provider.at("enabled"), false);
  EXPECT_EQ(provider.at("peer"), edited->peer);
  EXPECT_EQ(provider.at("network_secret"), edited->network_secret);
  EXPECT_EQ(provider.at("virtual_ip"), "not-an-ip");
  EXPECT_FALSE(last_started_network_name.empty());
  EXPECT_EQ(provider.at("network_name"), last_started_network_name);
  provider["virtual_ip"] = edited->virtual_ip;
  std::ofstream(path) << disk;
  EXPECT_EQ(reload_settings(), settings_result_e::applied);
  EXPECT_FALSE(remote_connect::enabled());
}

TEST(RemoteConnectService, RetryKeepsAcceptedSettingsWhenFileIsMalformed) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  auto fixture = *load_settings(false);
  fixture.network_name.clear();
  ASSERT_TRUE(save_settings(fixture));
  runtime_available = false;
  ASSERT_EQ(start_if_enabled(), settings_result_e::retry_pending);

  const auto path = appdata_directory / "remote-connect.json";
  auto original = nlohmann::json::parse(std::ifstream(path));
  std::ofstream(path) << "{";
  runtime_available = true;
  std::jthread worker { retry_failed_settings };
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!runtime_start_calls.load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

  EXPECT_EQ(runtime_start_calls.load(), 1);
  EXPECT_TRUE(remote_connect::enabled());
  EXPECT_EQ(reload_settings(), settings_result_e::invalid);
  EXPECT_TRUE(remote_connect::enabled());
  EXPECT_EQ(std::ifstream(path).get(), '{');

  auto &provider = original.at("providers").at("easytier");
  provider["enabled"] = false;
  provider["peer"] = "udp://edited.example:11010";
  std::ofstream(path) << original;
  ASSERT_EQ(reload_settings(), settings_result_e::applied);
  EXPECT_FALSE(remote_connect::enabled());
  const auto repaired = load_settings(false);
  ASSERT_TRUE(repaired);
  EXPECT_FALSE(last_started_network_name.empty());
  EXPECT_EQ(repaired->network_name, last_started_network_name);
  EXPECT_EQ(repaired->peer, "udp://edited.example:11010");
  EXPECT_EQ(runtime_start_calls.load(), 1);
  ASSERT_TRUE(remote_connect::stop());
  EXPECT_EQ(start_if_enabled(), settings_result_e::applied);
  EXPECT_FALSE(remote_connect::enabled());
}

TEST(RemoteConnectService, ExplicitDisableAfterFailedStartupSkipsAnotherStart) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  runtime_start_failures = 1;
  EXPECT_EQ(start_if_enabled(), settings_result_e::retry_pending);
  auto saved = load_settings(false);
  ASSERT_TRUE(saved);
  saved->easytier_enabled = false;
  ASSERT_TRUE(save_settings(*saved));
  EXPECT_EQ(reload_settings(), settings_result_e::applied);
  EXPECT_FALSE(remote_connect::enabled());
  EXPECT_EQ(runtime_start_calls.load(), 0);
}

TEST(RemoteConnectService, ReapplyingAfterFailedNetworkNameChangeStartsCoreOnlyOnce) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  start_if_enabled();
  auto saved = load_settings(false);
  ASSERT_TRUE(saved);
  saved->network_name = "updated-network";
  ASSERT_TRUE(save_settings(*saved));
  runtime_start_failures = 1;
  EXPECT_EQ(reload_settings(), settings_result_e::retry_pending);
  EXPECT_EQ(runtime_start_calls.load(), 1);
  EXPECT_EQ(reload_settings(), settings_result_e::applied);
  EXPECT_EQ(reload_settings(), settings_result_e::applied);
  EXPECT_EQ(runtime_start_calls.load(), 2);
  EXPECT_EQ(last_started_network_name, "updated-network");
  EXPECT_EQ(last_started_discovery_peers, std::vector<std::string> { saved->custom_peer });
}

TEST(RemoteConnectService, StartupNormalizesBarePeerBeforeRemovingDuplicateBackups) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  auto saved = *load_settings(false);
  saved.custom_backup_peers = { "udp://backup.example:11010" };
  saved.saved_peers.push_back(saved.custom_backup_peers.front());
  ASSERT_TRUE(save_settings(saved));
  config::overrides["remote_connect_custom_peer"] = "BACKUP.example:011010";
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  EXPECT_EQ(last_started_discovery_peers, saved.custom_backup_peers);
  EXPECT_EQ(load_settings(false), saved);
  config::overrides["remote_connect_custom_peer"] = "backup.example:0";
  EXPECT_FALSE(load_settings(false));
}

TEST(RemoteConnectService, EditingTheCatalogueKeepsTheCommandLinePeerOutOfSavedBindings) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  auto saved = *load_settings(false);
  const std::string backup = "tcp://backup.example:443";
  saved.custom_backup_peers = {backup};
  saved.saved_peers.push_back(backup);
  while (saved.saved_peers.size() < max_saved_peers) {
    saved.saved_peers.push_back("udp://node-" + std::to_string(saved.saved_peers.size()) + ".example:11010");
  }
  ASSERT_TRUE(save_settings(saved));
  const std::string temporary = "udp://temporary.example:11010";
  config::overrides["remote_connect_custom_peer"] = temporary;
  ASSERT_EQ(start_if_enabled(), settings_result_e::applied);
  EXPECT_EQ(last_started_discovery_peers, (std::vector<std::string> {temporary, backup}));
  auto state = remote_connect::status();
  EXPECT_EQ(state.saved_peers, saved.saved_peers);
  EXPECT_EQ(state.custom_peer, saved.custom_peer);
  EXPECT_EQ(state.custom_peers, (std::vector<std::string> {saved.custom_peer, backup}));
  state.peer_names[backup] = "Backup";
  ASSERT_EQ(set_peer_configuration(state.saved_peers, state.peer_names, state.custom_peers), settings_result_e::applied);
  EXPECT_EQ(runtime_start_attempts, 1);
  saved.peer_names = state.peer_names;
  EXPECT_EQ(load_settings(false), saved);

  runtime_stop_allowed = false;
  EXPECT_EQ(set_enabled(false), settings_result_e::retry_pending);
  runtime_stop_allowed = true;
  const auto pending = remote_connect::status();
  EXPECT_EQ(pending.saved_peers, saved.saved_peers);
  EXPECT_EQ(pending.custom_peers, state.custom_peers);
  EXPECT_EQ(pending.peer_names, saved.peer_names);
}

TEST(RemoteConnectService, OverriddenAddressDoesNotReplaceDiskValue) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  auto fixture = *load_settings(false);
  config::overrides["remote_connect_virtual_ip"] = "100.64.10.1";
  fixture.virtual_ip = "100.64.10.2";
  ASSERT_TRUE(save_settings(fixture));
  start_if_enabled();
  ASSERT_EQ(runtime_start_calls.load(), 1);
  auto saved = load_settings(false);
  ASSERT_TRUE(saved);
  EXPECT_EQ(saved->virtual_ip, "100.64.10.2");
  config::overrides.clear();
  EXPECT_FALSE(load_settings(false));
}

TEST(RemoteConnectService, ProviderSettingsSurviveIndependentSwitches) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  const auto path = appdata_directory / "remote-connect.json";
  auto fixture = *load_settings(false);
  fixture.easytier_enabled = false;
  ASSERT_TRUE(save_settings(fixture));
  start_if_enabled();
  EXPECT_FALSE(remote_connect::enabled());
  auto doc = nlohmann::json::parse(std::ifstream(path));
  EXPECT_EQ(runtime_start_calls.load(), 0);
  ASSERT_EQ(doc.at("version"), 1);
  EXPECT_FALSE(doc.contains("enabled"));
  EXPECT_EQ(doc.at("providers").at("easytier").at("network_secret"), "remote-secret");
  doc["providers"]["future"] = {{"enabled", true}, {"option", 7}};
  std::ofstream(path) << doc;
  auto settings = load_settings(false);
  ASSERT_TRUE(settings);
  reload_settings();
  EXPECT_FALSE(remote_connect::enabled());
  settings->easytier_enabled = true;
  ASSERT_TRUE(save_settings(*settings));
  reload_settings();
  EXPECT_TRUE(remote_connect::enabled());
  EXPECT_EQ(nlohmann::json::parse(std::ifstream(path)).at("providers").at("future"), doc.at("providers").at("future"));
}

TEST(RemoteConnectService, CompletedSettingsCanRepairAnIncompleteProvider) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  auto valid = load_settings(true);
  ASSERT_TRUE(valid);
  std::ofstream(host_key_path()) << "existing";
  const auto path = appdata_directory / "remote-connect.json";
  auto doc = nlohmann::json::parse(std::ifstream(path));
  doc["providers"]["easytier"]["network_name"] = "";
  doc["providers"]["future"] = {{"enabled", true}};
  std::ofstream(path) << doc;
  EXPECT_FALSE(load_settings(false));
  ASSERT_TRUE(save_settings(*valid));
  auto repaired = load_settings(false);
  ASSERT_TRUE(repaired);
  EXPECT_EQ(repaired->network_name, valid->network_name);
  EXPECT_EQ(nlohmann::json::parse(std::ifstream(path)).at("providers").at("future"), doc.at("providers").at("future"));
}
