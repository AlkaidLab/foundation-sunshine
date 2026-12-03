#include "service.h"
#include "device_authorization.h"
#include "device_record_store.h"
#include "easytier.h"
#include "host_key.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <vector>

#include <openssl/rand.h>

#include "src/config.h"
#include "src/logging_severity.h"
#include "src/network.h"
#include "src/nvhttp.h"

namespace remote_connect {
  namespace {
    std::mutex service_mutex;
    std::recursive_mutex pairing_mutex;
    lan_enrollment_t lan_enrollment;
    easytier::runtime_t runtime;
    std::string last_error;

    // The authorized client keys are a projection of the device record: the
    // EasyTier public keys the core is told to authorize when it next starts,
    // and the ones the running core was started with. They are set only by the
    // authorizer's apply effect, so they cannot drift from the record.
    std::vector<std::string> authorized_client_keys;

    std::mutex adoption_mutex;
    // The device record that has been read and recovered, and from where. It
    // is adopted once per location, before the core is first started.
    std::filesystem::path adopted_record_path;
    bool devices_adopted = false;

    std::string
    random_hex(std::size_t byte_count) {
      std::vector<unsigned char> bytes(byte_count);
      if (RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1) {
        throw std::runtime_error("Unable to generate secure random data");
      }

      static constexpr char alphabet[] = "0123456789abcdef";
      std::string result;
      result.reserve(byte_count * 2);
      for (auto value : bytes) {
        result.push_back(alphabet[value >> 4]);
        result.push_back(alphabet[value & 0x0f]);
      }
      return result;
    }

    std::string
    random_virtual_ip() {
      for (int attempt = 0; attempt < 64; ++attempt) {
        const auto seed = random_hex(2);
        const auto octet_b = 64 + (std::stoul(seed.substr(0, 2), nullptr, 16) % 64);
        const auto octet_c = std::stoul(seed.substr(2, 2), nullptr, 16);
        const auto candidate = "100." + std::to_string(octet_b) + "." + std::to_string(octet_c) + ".1";
        if (!easytier::virtual_subnet_conflicts(candidate)) return candidate;
      }
      throw std::runtime_error("Unable to find a remote virtual subnet that does not overlap an active local network");
    }

    enrollment_t
    current_enrollment() {
      return {
        config::nvhttp.remote_connect_profile,
        config::nvhttp.remote_connect_virtual_ip,
        config::nvhttp.remote_connect_network_name,
        config::nvhttp.remote_connect_network_secret,
        config::nvhttp.remote_connect_peer,
      };
    }

    void
    apply_enrollment(const enrollment_t &value) {
      config::nvhttp.remote_connect_profile = value.profile;
      config::nvhttp.remote_connect_virtual_ip = value.virtual_ip;
      config::nvhttp.remote_connect_network_name = value.network_name;
      config::nvhttp.remote_connect_network_secret = value.network_secret;
      config::nvhttp.remote_connect_peer = value.peer;
    }

    bool
    ensure_config_locked() {
      if (config::nvhttp.remote_connect_peer.empty()) {
        last_error = "Remote access requires an explicitly configured discovery peer";
        return false;
      }
      const auto previous = current_enrollment();

      std::map<std::string, std::string> updates;
      try {
        std::optional<std::string> seed;
        const auto get_seed = [&seed]() -> const std::string & {
          if (!seed) seed = random_hex(16);
          return *seed;
        };
        if (config::nvhttp.remote_connect_profile.empty()) {
          const auto &seed = get_seed();
          config::nvhttp.remote_connect_profile = "host-" + seed.substr(0, 16);
          updates["remote_connect_profile"] = config::nvhttp.remote_connect_profile;
        }
        if (config::nvhttp.remote_connect_virtual_ip.empty()) {
          config::nvhttp.remote_connect_virtual_ip = random_virtual_ip();
          updates["remote_connect_virtual_ip"] = config::nvhttp.remote_connect_virtual_ip;
        }
        if (config::nvhttp.remote_connect_network_name.empty()) {
          const auto &seed = get_seed();
          config::nvhttp.remote_connect_network_name = "remote-" + seed.substr(0, 20);
          updates["remote_connect_network_name"] = config::nvhttp.remote_connect_network_name;
        }
        if (config::nvhttp.remote_connect_network_secret.empty()) {
          config::nvhttp.remote_connect_network_secret = random_hex(32);
          updates["remote_connect_network_secret"] = config::nvhttp.remote_connect_network_secret;
        }
        if (updates.empty() || config::update_config(updates)) return true;
        last_error = "Unable to persist remote connection configuration";
      }
      catch (const std::exception &e) {
        last_error = e.what();
      }

      apply_enrollment(previous);
      return false;
    }

    // A path as text for a message, UTF-8 on every platform. Asking a Windows
    // path for a narrow string gives the local code page instead.
    std::string
    path_text(const std::filesystem::path &path) {
      const auto text = path.u8string();
      return { reinterpret_cast<const char *>(text.data()), text.size() };
    }

    std::filesystem::path
    host_key_path() {
      return easytier::state_directory() / "remote-host-key.json";
    }

    // The key the core shows to devices, which write its public half down and
    // refuse a host that shows another. It is made the first time the core is
    // about to start and stays from then on.
    //
    // A file that is there but cannot be used stops remote access instead of
    // being replaced, for the same reason as the device record: a new key
    // would turn every paired device away, and the old one may still be
    // recoverable.
    bool
    ensure_host_key_locked(host_key::key_pair_t &out) {
      const auto path = host_key_path();
      const auto loaded = host_key::load(path);
      switch (loaded.status) {
        case host_key::load_status_e::fresh: {
          const auto generated = host_key::generate();
          if (!generated || !host_key::store(path, generated->private_key)) {
            last_error = "Unable to create the remote host key";
            return false;
          }
          out = *generated;
          return true;
        }
        case host_key::load_status_e::loaded: {
          const auto public_key = host_key::public_key_of(*loaded.private_key);
          if (!public_key) {
            last_error = "The remote host key cannot be used, so remote access stays off: " + path_text(path);
            return false;
          }
          out = {*loaded.private_key, *public_key};
          return true;
        }
        case host_key::load_status_e::invalid:
          last_error = "The remote host key is not valid, so remote access stays off rather than showing devices a different key: " + path_text(path);
          return false;
        case host_key::load_status_e::unreadable:
          last_error = "The remote host key could not be read, so remote access stays off: " + path_text(path);
          return false;
      }
      return false;
    }

    bool
    start_locked() {
      if (!runtime.available()) {
        last_error = easytier::installation_required_error;
        return false;
      }
      if (!ensure_config_locked()) return false;
      host_key::key_pair_t host_key;
      if (!ensure_host_key_locked(host_key)) return false;
      const bool started = runtime.start(
        current_enrollment(),
        host_key,
        authorized_client_keys,
        config::nvhttp.sunshine_name,
        last_error
      );
      if (started) last_error.clear();
      return started;
    }

    bool
    stop_locked() {
      if (runtime.stop()) {
        last_error.clear();
        return true;
      }
      last_error = "Unable to confirm EasyTier process exit";
      BOOST_LOG(error) << last_error;
      return false;
    }

    // The core is told who is authorized only when it starts, so putting a
    // changed authorized set in force means a restart, which interrupts every
    // current remote session on this host.
    bool
    realign_runtime_locked() {
      if (!runtime.stop()) {
        last_error = "Unable to confirm EasyTier process exit";
        return false;
      }
      const bool started = start_locked();
      if (!started && !runtime.stop()) last_error = "Unable to confirm EasyTier process exit";
      return started;
    }

    std::filesystem::path
    device_record_path() {
      return easytier::state_directory() / "remote-devices.json";
    }

    // Lock order: the authorizer's lock is taken before the service lock, by
    // the apply effect below. Nothing that holds the service lock may call
    // into the authorizer, or the two would deadlock.
    device_authorization_effects_t
    authorization_effects() {
      device_authorization_effects_t effects;
      effects.persist = [](const credential_transaction::record_t &record) {
        return device_record_store::store(device_record_path(), record);
      };
      effects.apply = [](const std::vector<std::string> &keys) {
        std::lock_guard lock(service_mutex);
        authorized_client_keys = keys;
        std::string state_error;
        // Not running: the next start picks the set up.
        if (!runtime.running(state_error)) {
          if (state_error.empty()) return true;
          // A failed query is not proof of exit. Close and verify before
          // accepting any change to the authorized keys.
          if (!runtime.stop()) {
            last_error = "Unable to confirm EasyTier process exit";
            return false;
          }
          return true;
        }
        return realign_runtime_locked();
      };
      effects.next_transaction_id = []() -> std::optional<credential_transaction::transaction_id_t> {
        credential_transaction::transaction_id_t id {};
        // A zero id is what reduce() treats as "no transaction".
        if (RAND_bytes(id.data(), static_cast<int>(id.size())) != 1 ||
            std::all_of(id.begin(), id.end(), [](std::uint8_t byte) { return byte == 0; })) {
          return std::nullopt;
        }
        return id;
      };
      return effects;
    }

    std::unique_ptr<device_authorizer_t> authorizer = std::make_unique<device_authorizer_t>(authorization_effects());

    // Reads the device record and recovers one a crash left mid-transaction.
    // It has to run before the service lock is taken: adopting a record
    // realigns the runtime, and that takes the service lock.
    bool
    ensure_devices_adopted() {
      std::lock_guard lock(adoption_mutex);
      const auto path = device_record_path();
      const auto refuse = [&path](const std::string &message) {
        {
          std::lock_guard lock(service_mutex);
          last_error = runtime.stop() ? message : message + "; unable to confirm EasyTier process exit";
        }
        BOOST_LOG(error) << message;
        return false;
      };

      const auto pairings_valid = [](const auto &entries) {
        std::set<std::uint8_t> addresses;
        for (const auto &device : entries) {
          if (!nvhttp::client_certificate_matches(device.id, device.gamestream_certificate_sha256) ||
              !addresses.insert(lan_client_octet(device.gamestream_certificate_sha256)).second) return false;
        }
        return true;
      };
      if (devices_adopted && adopted_record_path == path) {
        return pairings_valid(authorizer->devices()) ||
               refuse("A remote device is no longer paired or its virtual address conflicts; remote access stays off");
      }

      const auto loaded = device_record_store::load(path);

      // Neither of these may be treated as "no devices". Starting from an
      // empty record would authorize nobody, which is safe by itself, but the
      // next enrollment would then overwrite a file that may still hold this
      // host's devices.
      switch (loaded.status) {
        case device_record_store::load_status_e::invalid:
          return refuse("The remote device record is not valid, so remote access stays off to keep it from being overwritten: " + path_text(path));
        case device_record_store::load_status_e::unreadable:
          return refuse("The remote device record could not be read, so remote access stays off: " + path_text(path));
        case device_record_store::load_status_e::fresh:
        case device_record_store::load_status_e::loaded:
          break;
      }

      std::vector<credential_transaction::device_t> active;
      for (const auto &[id, device] : loaded.record.active) {
        (void) id;
        active.push_back(device);
      }
      if (!pairings_valid(active)) {
        return refuse("A remote device is no longer paired or its virtual address conflicts; remote access stays off");
      }

      const auto adopted = authorizer->adopt(loaded.record);
      if (!adopted.success) return refuse(adopted.error);
      adopted_record_path = path;
      devices_adopted = true;
      return true;
    }
  }  // namespace

  std::recursive_mutex &paired_enrollment_mutex() { return pairing_mutex; }

  std::optional<lan_challenge_t>
  issue_lan_challenge(const lan_client_identity_t &identity) {
    std::lock_guard pairing_lock(pairing_mutex);
    if (!nvhttp::client_certificate_matches(identity.uuid, identity.certificate_sha256) ||
        !ensure_devices_adopted()) return std::nullopt;
    {
      std::lock_guard lock(service_mutex);
      std::string ignored;
      if (!config::nvhttp.remote_connect_enabled || !runtime.running(ignored)) return std::nullopt;
    }
    return lan_enrollment.issue(identity);
  }

  std::optional<lan_enrollment_result_t>
  complete_lan_enrollment(const lan_client_identity_t &identity, const lan_bytes_t &challenge,
                          const lan_bytes_t &client_public_key, const lan_bytes_t &proof) {
    std::lock_guard pairing_lock(pairing_mutex);
    if (!nvhttp::client_certificate_matches(identity.uuid, identity.certificate_sha256) ||
        !ensure_devices_adopted()) return std::nullopt;
    std::optional<lan_enrollment_result_t> result;
    {
      std::lock_guard lock(service_mutex);
      std::string ignored;
      if (!config::nvhttp.remote_connect_enabled || !runtime.running(ignored)) return std::nullopt;
      host_key::key_pair_t host;
      if (!ensure_host_key_locked(host)) return std::nullopt;
      const auto &host_ip = config::nvhttp.remote_connect_virtual_ip;
      const auto last_dot = host_ip.rfind('.');
      if (last_dot == std::string::npos || host_ip.substr(last_dot + 1) != "1" ||
          config::nvhttp.remote_connect_network_name.empty() || config::nvhttp.remote_connect_peer.empty()) return std::nullopt;
      result = lan_enrollment_result_t {
        config::nvhttp.remote_connect_network_name,
        core_config::key_hex(host.public_key),
        host_ip,
        host_ip.substr(0, last_dot + 1) + std::to_string(lan_client_octet(identity.certificate_sha256)),
        config::nvhttp.remote_connect_peer,
        net::map_port(nvhttp::PORT_HTTP),
      };
    }
    auto candidate = lan_enrollment.complete(identity, challenge, client_public_key, proof);
    if (!candidate) return std::nullopt;
    // Pairing mutations and this commit use the same outer lock. Both the
    // mTLS identity and enabled pairing were rechecked above under that lock.
    const auto authorized = authorizer->authorize_proven_lan(*candidate);
    if (!authorized.success) return std::nullopt;
    std::lock_guard lock(service_mutex);
    std::string ignored;
    if (!config::nvhttp.remote_connect_enabled || !runtime.running(ignored)) return std::nullopt;
    return result;
  }

  bool revoke_lan_pairing(std::string_view client_uuid) {
    std::lock_guard pairing_lock(pairing_mutex);
    {
      std::lock_guard lock(service_mutex);
      if (!config::nvhttp.remote_connect_enabled &&
          device_record_store::load(device_record_path()).status == device_record_store::load_status_e::fresh) {
        return runtime.stop();
      }
    }
    if (!ensure_devices_adopted()) return false;
    const auto active = authorizer->devices();
    const auto it = std::find_if(active.begin(), active.end(), [&](const auto &device) { return device.id == client_uuid; });
    return it == active.end() || authorizer->revoke(it->id).success;
  }

  bool revoke_all_lan_pairings() {
    std::lock_guard pairing_lock(pairing_mutex);
    {
      std::lock_guard lock(service_mutex);
      if (!config::nvhttp.remote_connect_enabled &&
          device_record_store::load(device_record_path()).status == device_record_store::load_status_e::fresh) {
        return runtime.stop();
      }
    }
    if (!ensure_devices_adopted()) return false;
    for (const auto &device : authorizer->devices()) {
      if (!authorizer->revoke(device.id).success) return false;
    }
    return true;
  }

  bool
  stop() {
    std::lock_guard pairing_lock(pairing_mutex);
    std::lock_guard lock(service_mutex);
    return stop_locked();
  }

  void
  start_if_enabled() {
    std::lock_guard pairing_lock(pairing_mutex);
    {
      std::lock_guard lock(service_mutex);
      if (!config::nvhttp.remote_connect_enabled) return;
      if (config::nvhttp.remote_connect_peer.empty()) {
        last_error = "Remote access requires an explicitly configured discovery peer";
        BOOST_LOG(warning) << "Remote connection failed to start: " << last_error;
        return;
      }
    }
    if (!ensure_devices_adopted()) {
      std::string message;
      {
        std::lock_guard lock(service_mutex);
        message = last_error;
      }
      BOOST_LOG(warning) << "Remote connection failed to start: " << message;
      return;
    }
    std::lock_guard lock(service_mutex);
    if (config::nvhttp.remote_connect_enabled && !start_locked()) {
      BOOST_LOG(warning) << "Remote connection failed to start: " << last_error;
    }
  }

}  // namespace remote_connect
