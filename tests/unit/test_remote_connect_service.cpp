#include <array>
#include <atomic>
#include <chrono>
#include <thread>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

#ifndef _WIN32
  #include <unistd.h>
#endif

#include <gtest/gtest.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>

#include "src/config.h"
#include "src/remote_connect/settings.h"
#include <nlohmann/json.hpp>
#include "src/logging_severity.h"
#include "src/remote_connect/credential_transaction.h"
#include "src/remote_connect/device_record_store.h"
#include "src/remote_connect/easytier.h"
#include "src/remote_connect/host_key.h"
#include "src/remote_connect/service.h"

#include "test_temp_paths.h"

boost::log::sources::severity_logger<int> warning;
boost::log::sources::severity_logger<int> error;
boost::log::sources::severity_logger<int> info;

namespace nvhttp {
  std::map<std::string, remote_connect::lan_bytes_t> paired_certificates;
  std::set<std::string> disabled_clients;
  std::set<std::string> recently_paired_clients;
  bool save_pairing_allowed = true;

  bool is_client_enabled(const std::string &uuid) {
    return paired_certificates.contains(uuid) && !disabled_clients.contains(uuid);
  }

  bool client_certificate_matches(const std::string &uuid, const remote_connect::lan_bytes_t &sha256) {
    return is_client_enabled(uuid) && paired_certificates.at(uuid) == sha256;
  }

  bool consume_recent_pairing(const std::string &uuid) {
    return is_client_enabled(uuid) && recently_paired_clients.erase(uuid) != 0;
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

  bool runtime_available;
  bool runtime_query_fails = false;
  bool runtime_stop_allowed = true;
  bool runtime_exits_after_start = false;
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

  // Every key set the fake core was started with, in order.
  std::mutex start_keys_mutex;
  std::vector<std::vector<std::string>> start_keys_history;
  std::optional<host_key::public_key_t> last_started_host_key;
  std::string last_started_network_name;
  std::vector<std::string> last_started_discovery_peers;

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
    nvhttp::recently_paired_clients.clear();
    nvhttp::save_pairing_allowed = true;
    runtime_available = true;
    runtime_query_fails = false;
    runtime_stop_allowed = true;
    runtime_exits_after_start = false;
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
    ASSERT_TRUE(save_settings({true, "100.64.10.1", "remote-network", "remote-secret", "udp://peer.example:11010", ""}));
  }
}  // namespace

namespace config {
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
  virtual_subnet_conflicts(const std::string &) {
    return false;
  }

  runtime_t::runtime_t():
      state_(std::make_unique<state_t>()) {
  }

  runtime_t::~runtime_t() = default;

  bool
  runtime_t::available() const {
    return runtime_available;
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
    }
    runtime_start_calls.fetch_add(1);
    state_->launched = true;
    state_->running = !runtime_exits_after_start;
    runtime_exits_after_start = false;
    return true;
  }

  bool
  runtime_t::stop() {
    if (!runtime_stop_allowed) return false;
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

class RemoteConnectLanEnrollment: public testing::TestWithParam<bool> {};

TEST_P(RemoteConnectLanEnrollment, PairedLanProofPersistsAndRevocationClosesTheDevice) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  auto fixture = *load_settings(false);
  fixture.peer.clear();
  ASSERT_TRUE(save_settings(fixture));
  remote_connect::start_if_enabled();
  ASSERT_GT(runtime_start_calls.load(), 0);
  lan_client_identity_t identity {"phone", {}};
  identity.certificate_sha256.fill(0x43);
  const bool just_paired = GetParam();
  if (just_paired) {
    nvhttp::recently_paired_clients.insert(identity.uuid);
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
  const auto enroll = [&](const lan_challenge_t &current, std::optional<lan_enrollment_result_t> &result) {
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
    result = complete_lan_enrollment(identity, current.challenge, public_key, proof, approval_code, &new_approval_id);
  };
  std::optional<lan_enrollment_result_t> result;
  enroll(*challenge, result);
  if (!just_paired) {
    ASSERT_FALSE(result);
    EXPECT_TRUE(device_record_store::load(device_record_path()).record.active.empty());
    const auto pending = pending_lan_approval(identity.uuid);
    ASSERT_TRUE(pending);
    EXPECT_EQ(approval_code, format_lan_hex(pending->request_id).substr(0, 8));
    EXPECT_EQ(new_approval_id, format_lan_hex(pending->request_id));
    const auto retry_challenge = issue_lan_challenge(identity);
    ASSERT_TRUE(retry_challenge);
    enroll(*retry_challenge, result);
    EXPECT_FALSE(result);
    EXPECT_TRUE(new_approval_id.empty());
    EXPECT_EQ(approval_code, format_lan_hex(pending->request_id).substr(0, 8));
    ASSERT_TRUE(approve_lan_enrollment(identity.uuid, pending->request_id));
    const auto approved_challenge = issue_lan_challenge(identity);
    ASSERT_TRUE(approved_challenge);
    enroll(*approved_challenge, result);
  }
  ASSERT_TRUE(result);
  EXPECT_TRUE(approval_code.empty());
  EXPECT_TRUE(new_approval_id.empty());
  EXPECT_FALSE(pending_lan_approval(identity.uuid));
  const auto active_host_key = started_host_key();
  ASSERT_TRUE(active_host_key);
  EXPECT_EQ(result->host_public_key, format_lan_hex(*active_host_key));
  EXPECT_EQ(result->network_name, "remote-network");
  EXPECT_EQ(result->host_virtual_ipv4, "100.64.10.1");
  EXPECT_EQ(result->client_virtual_ipv4, "100.64.10." + std::to_string(lan_client_octet(identity.certificate_sha256)));
  const std::vector<std::string> expected_discovery_peers {
    "udp://dreamlife.indevs.in:11010",
    "tcp://dreamlife.indevs.in:11010",
  };
  EXPECT_EQ(last_started_discovery_peers, expected_discovery_peers);
  EXPECT_EQ(result->discovery_peers, last_started_discovery_peers);
  EXPECT_EQ(result->http_port, 47989);
  const auto stored = device_record_store::load(device_record_path());
  ASSERT_EQ(stored.record.active.size(), 1u);
  EXPECT_EQ(stored.record.active.at(identity.uuid).gamestream_certificate_sha256, identity.certificate_sha256);
  EXPECT_EQ(stored.record.active.at(identity.uuid).easytier_public_key, public_key);
  std::optional<lan_enrollment_result_t> retry;
  enroll(*challenge, retry);
  EXPECT_FALSE(retry);

  const auto saved_key = host_key::load(host_key_path()).private_key;
  ASSERT_TRUE(saved_key);
  ASSERT_TRUE(std::filesystem::remove(host_key_path()));
  const auto new_challenge = issue_lan_challenge(identity);
  ASSERT_TRUE(new_challenge);
  const auto previous_starts = runtime_start_calls.load();
  enroll(*new_challenge, retry);
  ASSERT_TRUE(retry);
  EXPECT_EQ(retry->host_public_key, format_lan_hex(*active_host_key));
  EXPECT_FALSE(std::filesystem::exists(host_key_path()));
  EXPECT_EQ(runtime_start_calls.load(), previous_starts);
  ASSERT_TRUE(host_key::store(host_key_path(), *saved_key));
  ASSERT_TRUE(revoke_lan_pairing(identity.uuid));
  EXPECT_TRUE(device_record_store::load(device_record_path()).record.active.empty());
  EXPECT_TRUE(start_keys().back().empty());
}

INSTANTIATE_TEST_SUITE_P(Authorization, RemoteConnectLanEnrollment, testing::Bool(), [](const auto &info) {
  return info.param ? "RecentPin" : "HostConfirmation";
});

TEST(RemoteConnectService, ExplicitDiscoveryPeerReplacesPresets) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  start_if_enabled();
  ASSERT_EQ(runtime_start_calls.load(), 1);
  EXPECT_EQ(last_started_discovery_peers, std::vector<std::string> { "udp://peer.example:11010" });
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
  EXPECT_TRUE(saved->network_name.starts_with("remote-"));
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
  EXPECT_EQ(stored.record.tombstones.size(), 1u);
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
  EXPECT_TRUE(paused.record.tombstones.empty());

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
  ASSERT_EQ(revoked.record.tombstones.size(), 1u);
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

TEST(RemoteConnectService, PauseFailsWhenProcessCannotBeConfirmedStopped) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({device("phone", 0x11, 0x43)})));
  start_if_enabled();
  ASSERT_EQ(start_keys().size(), 1u);
  runtime_stop_allowed = false;
  EXPECT_EQ(set_lan_pairing_enabled("phone", false), pairing_update_e::close_failed);
  EXPECT_TRUE(nvhttp::is_client_enabled("phone"));
  EXPECT_EQ(start_keys().size(), 1u);
  runtime_stop_allowed = true;
}

TEST(RemoteConnectService, FailedPairingWritePreservesCurrentAuthorization) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({device("phone", 0x11, 0x43)})));
  start_if_enabled();
  ASSERT_EQ(start_keys().size(), 1u);
  nvhttp::save_pairing_allowed = false;
  EXPECT_EQ(set_lan_pairing_enabled("phone", false), pairing_update_e::update_failed);
  EXPECT_TRUE(nvhttp::is_client_enabled("phone"));
  ASSERT_EQ(start_keys().size(), 2u);
  EXPECT_EQ(start_keys().front(), start_keys().back());
}

TEST(RemoteConnectService, PairingUpdateRetriesFailedRestoreWithoutRewritingPermission) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  const std::vector<std::string> tablet_key {std::string(64, '2')};
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({
    device("phone", 0x11, 0x43), device("tablet", 0x22, 0x65),
  })));
  start_if_enabled();
  ASSERT_EQ(start_keys().size(), 1u);
  runtime_start_failures = 1;
  EXPECT_EQ(set_lan_pairing_enabled("phone", false), pairing_update_e::restore_failed);
  EXPECT_FALSE(nvhttp::is_client_enabled("phone"));
  EXPECT_EQ(start_keys().size(), 1u);

  nvhttp::save_pairing_allowed = false;
  EXPECT_EQ(set_lan_pairing_enabled("phone", false), pairing_update_e::success);
  ASSERT_EQ(start_keys().size(), 2u);
  EXPECT_EQ(start_keys().back(), tablet_key);
}

TEST(RemoteConnectService, UnchangedPermissionRestoresCoreThatExitsAfterLaunch) {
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
  ASSERT_EQ(start_keys().size(), 2u);
  EXPECT_EQ(start_keys().back(), std::vector<std::string> {std::string(64, '2')});
}

TEST(RemoteConnectService, SupervisorDoesNotRestartAfterStopOrAnUnknownProcessState) {
  configure_remote_connect();
  start_if_enabled();
  const auto now = std::chrono::steady_clock::now();
  runtime_query_fails = true;
  check_runtime_at(now);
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
  EXPECT_EQ(recovered.tombstones.at("phone"), phone);
  EXPECT_TRUE(start_keys().back().empty());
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
  EXPECT_EQ(last_started_discovery_peers, std::vector<std::string>{original->peer});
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
  const auto active_peer = edited->peer;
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
  EXPECT_EQ(last_started_discovery_peers, std::vector<std::string>{active_peer});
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

TEST(RemoteConnectService, ReapplyingAfterFailedPeerChangeStartsCoreOnlyOnce) {
  ASSERT_NO_FATAL_FAILURE(configure_remote_connect());
  start_if_enabled();
  auto saved = load_settings(false);
  ASSERT_TRUE(saved);
  saved->peer = "tcp://new.example:11010";
  ASSERT_TRUE(save_settings(*saved));
  runtime_start_failures = 1;
  EXPECT_EQ(reload_settings(), settings_result_e::retry_pending);
  EXPECT_EQ(runtime_start_calls.load(), 1);
  EXPECT_EQ(reload_settings(), settings_result_e::applied);
  EXPECT_EQ(reload_settings(), settings_result_e::applied);
  EXPECT_EQ(runtime_start_calls.load(), 2);
  EXPECT_EQ(last_started_discovery_peers, std::vector<std::string>{saved->peer});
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
