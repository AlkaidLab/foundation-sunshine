#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

#include <gtest/gtest.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>

#include "src/config.h"
#include "src/logging_severity.h"
#include "src/remote_connect/credential_transaction.h"
#include "src/remote_connect/device_record_store.h"
#include "src/remote_connect/easytier.h"
#include "src/remote_connect/host_key.h"
#include "src/remote_connect/service.h"

boost::log::sources::severity_logger<int> warning;
boost::log::sources::severity_logger<int> error;

namespace nvhttp {
  std::atomic<bool> pairing_matches {true};
  bool client_certificate_matches(const std::string &, const std::array<std::uint8_t, 32> &) { return pairing_matches.load(); }
}
namespace net {
  std::uint16_t map_port(int) { return 47989; }
}

// Test controls for the persistence seam; defined below next to config::nvhttp.
namespace config {
  extern std::atomic<bool> update_allowed;
  extern std::mutex last_update_mutex;
  extern std::map<std::string, std::string> last_update;
}  // namespace config

namespace {
  using namespace remote_connect;
  using credential_transaction::action_t;
  using credential_transaction::device_t;
  using credential_transaction::event_t;
  using credential_transaction::public_key_t;
  using credential_transaction::record_t;
  using credential_transaction::transaction_id_t;

  std::mutex runtime_mutex;
  std::condition_variable runtime_condition;
  bool block_runtime_start;
  bool runtime_start_entered;
  bool release_runtime_start;
  bool runtime_available;
  bool runtime_query_fails = false;
  bool runtime_stop_allowed = true;
  std::atomic<int> runtime_start_failures = 0;
  std::atomic<int> runtime_start_calls = 0;

  // Every key set the fake core was started with, in order.
  std::mutex start_keys_mutex;
  std::vector<std::vector<std::string>> start_keys_history;
  // The public half of the host key the fake core was started with, per start.
  std::mutex start_host_keys_mutex;
  std::vector<std::array<std::uint8_t, 32>> start_host_keys_history;

  // The folder easytier::state_directory() answers with. One fresh folder
  // per test: the service adopts the device record once per location.
  std::filesystem::path appdata_directory;
  std::filesystem::path previous_directory;

  std::string
  key_hex(std::uint8_t fill) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    for (int index = 0; index < 32; ++index) {
      out.push_back(digits[fill >> 4]);
      out.push_back(digits[fill & 0x0f]);
    }
    return out;
  }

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

  // The public half of the host key of every start, in order.
  std::vector<std::array<std::uint8_t, 32>>
  start_host_keys() {
    std::lock_guard lock(start_host_keys_mutex);
    return start_host_keys_history;
  }

  std::filesystem::path
  host_key_path() {
    return appdata_directory / "remote-host-key.json";
  }

  void
  reset_runtime_barrier() {
    std::lock_guard lock(runtime_mutex);
    block_runtime_start = true;
    runtime_start_entered = false;
    release_runtime_start = false;
  }

  bool
  wait_for_runtime_start() {
    using namespace std::chrono_literals;

    std::unique_lock lock(runtime_mutex);
    if (runtime_condition.wait_for(lock, 5s, []() { return runtime_start_entered; })) {
      return true;
    }

    // Never leave the async start blocked when the test barrier times out.
    release_runtime_start = true;
    lock.unlock();
    runtime_condition.notify_all();
    return false;
  }

  void
  allow_runtime_start() {
    {
      std::lock_guard lock(runtime_mutex);
      release_runtime_start = true;
    }
    runtime_condition.notify_all();
  }

  void
  configure_remote_connect() {
    remote_connect::stop();
    nvhttp::pairing_matches.store(true);
    runtime_available = true;
    runtime_query_fails = false;
    runtime_stop_allowed = true;
    runtime_start_failures.store(0);
    runtime_start_calls.store(0);
    {
      std::lock_guard lock(start_keys_mutex);
      start_keys_history.clear();
    }
    {
      std::lock_guard lock(start_host_keys_mutex);
      start_host_keys_history.clear();
    }
    config::update_allowed.store(true);
    {
      std::lock_guard lock(config::last_update_mutex);
      config::last_update.clear();
    }

    std::error_code ignored;
    std::filesystem::remove_all(previous_directory, ignored);
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    static std::atomic<unsigned long long> sequence = 0;
    appdata_directory = std::filesystem::temp_directory_path() / ("sunshine-remote-connect-" + std::to_string(stamp) + "-" + std::to_string(++sequence));
    previous_directory = appdata_directory;
    std::filesystem::create_directories(appdata_directory);

    config::nvhttp = {};
    config::nvhttp.sunshine_name = "test-host";
    config::nvhttp.remote_connect_enabled = true;
    config::nvhttp.remote_connect_profile = "host-profile";
    config::nvhttp.remote_connect_virtual_ip = "100.64.10.1";
    config::nvhttp.remote_connect_network_name = "remote-network";
    config::nvhttp.remote_connect_network_secret = "remote-secret";
    config::nvhttp.remote_connect_peer = "udp://peer.example:11010";
  }
}  // namespace

namespace config {
  nvhttp_t nvhttp;

  // Test controls for the persistence seam: a failing write, and a record of
  // the most recent requested change.
  std::atomic<bool> update_allowed = true;
  std::mutex last_update_mutex;
  std::map<std::string, std::string> last_update;

  bool
  update_config(const std::map<std::string, std::string> &updates) {
    {
      std::lock_guard lock(last_update_mutex);
      last_update = updates;
    }
    return update_allowed.load();
  }
}  // namespace config

namespace remote_connect::easytier {
  struct runtime_t::state_t {
    bool running = false;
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

  bool
  runtime_t::running(std::string &error) {
    if (runtime_query_fails) {
      error = "Unable to query process";
      return false;
    }
    return state_->running;
  }

  bool
  runtime_t::start(
    const enrollment_t &,
    const host_key::key_pair_t &host_key,
    const std::vector<std::string> &authorized_client_keys,
    const std::string &,
    std::string &error) {
    if (!runtime_available || runtime_start_failures.load() > 0) {
      // A scheduled failure is consumed once, so a later restart can succeed.
      if (runtime_start_failures.load() > 0) runtime_start_failures.fetch_sub(1);
      error = installation_required_error;
      return false;
    }
    {
      std::lock_guard lock(start_keys_mutex);
      start_keys_history.push_back(authorized_client_keys);
    }
    {
      std::lock_guard lock(start_host_keys_mutex);
      start_host_keys_history.push_back(host_key.public_key);
    }
    std::unique_lock lock(runtime_mutex);
    runtime_start_calls.fetch_add(1);
    runtime_start_entered = true;
    runtime_condition.notify_all();
    if (block_runtime_start) {
      runtime_condition.wait(lock, []() { return release_runtime_start; });
    }
    state_->running = true;
    return true;
  }

  bool
  runtime_t::stop() {
    if (!runtime_stop_allowed) return false;
    state_->running = false;
    return true;
  }
}  // namespace remote_connect::easytier

TEST(RemoteConnectService, PairedLanProofPersistsAndRevocationClosesTheDevice) {
  configure_remote_connect();
  remote_connect::start_if_enabled();
  ASSERT_GT(runtime_start_calls.load(), 0);
  lan_client_identity_t identity {"phone", {}};
  identity.certificate_sha256.fill(0x43);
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
  key_t host(EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr, challenge->host_ephemeral_public_key.data(), 32), EVP_PKEY_free);
  ctx_t derive(EVP_PKEY_CTX_new(client.get(), nullptr), EVP_PKEY_CTX_free);
  ASSERT_TRUE(host);
  ASSERT_TRUE(derive);
  lan_bytes_t shared {};
  length = shared.size();
  ASSERT_EQ(EVP_PKEY_derive_init(derive.get()), 1);
  ASSERT_EQ(EVP_PKEY_derive_set_peer(derive.get(), host.get()), 1);
  ASSERT_EQ(EVP_PKEY_derive(derive.get(), shared.data(), &length), 1);
  constexpr char label[] = "SUNSHINE-VPLUS-LAN-ENROLL-V1";
  std::vector<std::uint8_t> transcript(label, label + sizeof(label));
  transcript.insert(transcript.end(), challenge->challenge.begin(), challenge->challenge.end());
  transcript.insert(transcript.end(), challenge->host_ephemeral_public_key.begin(), challenge->host_ephemeral_public_key.end());
  transcript.insert(transcript.end(), public_key.begin(), public_key.end());
  lan_bytes_t proof {};
  unsigned int produced = 0;
  ASSERT_NE(HMAC(EVP_sha256(), shared.data(), static_cast<int>(shared.size()), transcript.data(), transcript.size(), proof.data(), &produced), nullptr);
  ASSERT_EQ(produced, proof.size());
  const auto result = complete_lan_enrollment(identity, challenge->challenge, public_key, proof);
  ASSERT_TRUE(result);
  EXPECT_EQ(result->network_name, "remote-network");
  EXPECT_EQ(result->host_virtual_ipv4, "100.64.10.1");
  EXPECT_EQ(result->client_virtual_ipv4, "100.64.10." + std::to_string(lan_client_octet(identity.certificate_sha256)));
  EXPECT_EQ(result->http_port, 47989);
  const auto stored = device_record_store::load(device_record_path());
  ASSERT_EQ(stored.record.active.size(), 1u);
  EXPECT_EQ(stored.record.active.at(identity.uuid).gamestream_certificate_sha256, identity.certificate_sha256);
  EXPECT_EQ(stored.record.active.at(identity.uuid).easytier_public_key, public_key);
  EXPECT_FALSE(complete_lan_enrollment(identity, challenge->challenge, public_key, proof));
  ASSERT_TRUE(revoke_lan_pairing(identity.uuid));
  EXPECT_TRUE(device_record_store::load(device_record_path()).record.active.empty());
  EXPECT_TRUE(start_keys().back().empty());
}

TEST(RemoteConnectService, MissingPeerDoesNotCreateCredentialsOrStartCore) {
  configure_remote_connect();
  config::nvhttp.remote_connect_peer.clear();
  config::nvhttp.remote_connect_network_name.clear();
  start_if_enabled();
  EXPECT_EQ(runtime_start_calls.load(), 0);
  EXPECT_FALSE(std::filesystem::exists(host_key_path()));
  EXPECT_FALSE(std::filesystem::exists(device_record_path()));
  EXPECT_TRUE(config::nvhttp.remote_connect_network_name.empty());
  EXPECT_TRUE(config::last_update.empty());
}

TEST(RemoteConnectService, MissingRuntimeDoesNotCreateHostKeyOrConfiguration) {
  configure_remote_connect();
  config::nvhttp.remote_connect_network_name.clear();
  runtime_available = false;
  start_if_enabled();
  EXPECT_EQ(runtime_start_calls.load(), 0);
  EXPECT_FALSE(std::filesystem::exists(host_key_path()));
  EXPECT_TRUE(config::nvhttp.remote_connect_network_name.empty());
  EXPECT_TRUE(config::last_update.empty());
}

TEST(RemoteConnectService, DisabledWithoutRemoteRecordAllowsUnpairWithoutRuntime) {
  configure_remote_connect();
  config::nvhttp.remote_connect_enabled = false;
  runtime_available = false;
  EXPECT_TRUE(revoke_lan_pairing("phone"));
  EXPECT_TRUE(revoke_all_lan_pairings());
  EXPECT_EQ(runtime_start_calls.load(), 0);
  EXPECT_FALSE(std::filesystem::exists(device_record_path()));
}

TEST(RemoteConnectService, DisabledWithStoredGrantStillRevokesIt) {
  configure_remote_connect();
  config::nvhttp.remote_connect_enabled = false;
  runtime_available = false;
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({device("phone", 0x11, 0x43)})));
  ASSERT_TRUE(revoke_lan_pairing("phone"));
  const auto stored = device_record_store::load(device_record_path());
  EXPECT_TRUE(stored.record.active.empty());
  EXPECT_EQ(stored.record.tombstones.size(), 1u);
  EXPECT_EQ(runtime_start_calls.load(), 0);
}

TEST(RemoteConnectService, DisabledWithUnreadableRecordRefusesUnpair) {
  configure_remote_connect();
  config::nvhttp.remote_connect_enabled = false;
  std::ofstream(device_record_path()) << "invalid record";
  EXPECT_FALSE(revoke_lan_pairing("phone"));
  EXPECT_EQ(runtime_start_calls.load(), 0);
}

TEST(RemoteConnectService, RevocationFailsWhenProcessCannotBeConfirmedStopped) {
  configure_remote_connect();
  ASSERT_TRUE(device_record_store::store(device_record_path(), stable_record({device("phone", 0x11, 0x43)})));
  start_if_enabled();
  ASSERT_GT(runtime_start_calls.load(), 0);
  runtime_query_fails = true;
  runtime_stop_allowed = false;
  EXPECT_FALSE(revoke_lan_pairing("phone"));
  // A failed close can never acknowledge unpairing. Reset the fake so the
  // next test's setup can close its simulated core.
  runtime_query_fails = false;
  runtime_stop_allowed = true;
}
