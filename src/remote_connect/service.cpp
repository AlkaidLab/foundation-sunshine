#include "service.h"
#include "device_authorization.h"
#include "device_record_store.h"
#include "easytier.h"
#include "host_key.h"
#include "protected_file.h"
#include "settings.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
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
    using namespace std::chrono_literals;
    using steady_clock = std::chrono::steady_clock;
    constexpr auto first_retry_delay = 2s;

    std::mutex service_mutex;
    std::recursive_mutex pairing_mutex;
    lan_enrollment_t lan_enrollment;
    easytier::runtime_t runtime;
    std::string last_error;
    std::optional<host_key::public_key_t> running_host_key;
    std::optional<settings_t> settings;
    settings_t disk_settings;
    // Guarded by pairing_mutex. Only uncommitted, generated identity fields are set.
    std::optional<settings_t> pending_defaults;
    // The retry worker only consumes explicitly accepted settings, never a later file edit.
    std::optional<settings_t> retry_settings;
    std::condition_variable_any retry_changed;
    bool accepting_settings = false;
    bool restore_pending = false;
    std::optional<steady_clock::time_point> retry_at;
    std::optional<steady_clock::time_point> healthy_since;
    auto retry_delay = first_retry_delay;

    // The active record is adopted before the core starts. The pairing
    // mutex protects its adoption and all grant or pairing changes.
    std::filesystem::path adopted_record_path;
    bool devices_adopted = false;

    bool
    enabled_locked() {
      return settings && settings->easytier_enabled;
    }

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

    std::vector<std::string>
    discovery_peers() {
      if (!settings->peer.empty()) {
        return { settings->peer };
      }
      return {
        "udp://dreamlife.indevs.in:11010",
        "tcp://dreamlife.indevs.in:11010",
      };
    }

    enrollment_t
    current_enrollment() {
      return {
        settings->virtual_ip,
        settings->network_name,
        settings->network_secret,
        discovery_peers(),
      };
    }

    void
    apply_enrollment(const enrollment_t &value) {
      settings->virtual_ip = value.virtual_ip;
      settings->network_name = value.network_name;
      settings->network_secret = value.network_secret;
    }

    bool
    ensure_config_locked() {
      const auto previous = current_enrollment();

      settings_t generated;
      try {
        if (settings->virtual_ip.empty()) {
          generated.virtual_ip = settings->virtual_ip = random_virtual_ip();
        }
        if (settings->network_name.empty()) {
          generated.network_name = settings->network_name = "remote-" + random_hex(10);
        }
        if (settings->network_secret.empty()) {
          generated.network_secret = settings->network_secret = random_hex(32);
        }
        if (generated.virtual_ip.empty() && generated.network_name.empty() && generated.network_secret.empty()) {
          return true;
        }
        if (!generated.virtual_ip.empty()) {
          disk_settings.virtual_ip = generated.virtual_ip;
        }
        if (!generated.network_name.empty()) {
          disk_settings.network_name = generated.network_name;
        }
        if (!generated.network_secret.empty()) {
          disk_settings.network_secret = generated.network_secret;
        }
        if (!persist_generated_defaults(generated)) {
          pending_defaults = std::move(generated);
        }
        return true;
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
    start_locked(const std::vector<std::string> &authorized_client_keys) {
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
      if (started) {
        running_host_key = host_key.public_key;
        restore_pending = false;
        retry_at.reset();
        healthy_since.reset();
        last_error.clear();
      }
      return started;
    }

    bool
    stop_locked() {
      if (runtime.stop()) {
        running_host_key.reset();
        last_error.clear();
        return true;
      }
      last_error = "Unable to confirm EasyTier process exit";
      BOOST_LOG(error) << last_error;
      return false;
    }

    bool
    close_for_refresh_locked() {
      std::string state_error;
      const bool was_running = runtime.running(state_error);
      if (!stop_locked()) return false;
      // A failed query can hide a core that was running. Only resume after
      // confirming it is gone and obtaining the current authorization set.
      restore_pending = enabled_locked() &&
                        (restore_pending || was_running || !state_error.empty());
      return true;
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
        std::string state_error;
        // An already stopped core takes its authorization set on the next start.
        if (!runtime.running(state_error)) {
          if (state_error.empty()) return true;
        }
        // Restart applies the new key set and interrupts remote sessions.
        restore_pending = enabled_locked();
        if (!stop_locked()) return false;
        if (!restore_pending || retry_at) return true;
        return start_locked(keys);
      };
      effects.permits = [](const credential_transaction::device_t &device) {
        return nvhttp::client_certificate_matches(device.id, device.gamestream_certificate_sha256);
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
      const auto path = device_record_path();
      const auto refuse = [](const std::string &message) {
        devices_adopted = false;
        {
          std::lock_guard lock(service_mutex);
          last_error = stop_locked() ? message : message + "; unable to confirm EasyTier process exit";
        }
        BOOST_LOG(error) << message;
        return false;
      };

      const bool previously_adopted = devices_adopted && adopted_record_path == path;
      if (previously_adopted && authorizer->ready()) return true;

      if (!protected_file::ensure_directory(path.parent_path())) return refuse("Unable to access the remote_connect directory");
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

      std::set<std::uint8_t> addresses;
      for (const auto &[id, device] : loaded.record.active) {
        (void) id;
        if (!addresses.insert(lan_client_octet(device.gamestream_certificate_sha256)).second) {
          return refuse("Remote virtual addresses conflict; remote access stays off");
        }
      }

      if (previously_adopted || loaded.record.phase != credential_transaction::phase_t::stable) {
        std::lock_guard lock(service_mutex);
        if (!close_for_refresh_locked()) return false;
      }
      const auto adopted = authorizer->adopt(loaded.record);
      if (!adopted.success) return refuse(adopted.error);
      adopted_record_path = path;
      devices_adopted = true;
      return true;
    }

    enum class start_reason_e { startup, required_restart, on_demand };

    // The caller owns pairing_mutex, so the pairing snapshot cannot change
    // during start.
    bool
    restart_with_current_pairings(start_reason_e reason) {
      const bool initial_start = reason == start_reason_e::startup;
      {
        std::lock_guard lock(service_mutex);
        if (!enabled_locked()) return true;
        if (reason == start_reason_e::on_demand) {
          if (!restore_pending && !running_host_key) return true;
          if (retry_at) return false;
        }
        if (!restore_pending && running_host_key) {
          std::string error;
          if (runtime.running(error)) return true;
          // The child can exit after launch returns. Preserve the restore
          // intent across stop_locked() clearing its old public key.
          restore_pending = true;
        }
      }
      auto keys = authorizer->authorized_keys();
      std::lock_guard lock(service_mutex);
      if (!keys) {
        if (initial_start) stop_locked();
        return false;
      }
      if (!initial_start && !stop_locked()) return false;
      if (start_locked(*keys)) return true;
      if (initial_start) {
        auto startup_error = last_error;
        if (stop_locked()) last_error = std::move(startup_error);
      }
      BOOST_LOG(warning) << "Remote connection failed to start: " << last_error;
      return false;
    }

    void
    schedule_recovery_locked(steady_clock::time_point now) {
      retry_at = now + retry_delay;
      BOOST_LOG(warning) << "Retrying EasyTier in " << retry_delay.count() << " seconds";
      retry_delay = std::min(retry_delay * 2, 60s);
    }

    // A revocation is safe once the old core has exited and its keys are
    // durably removed. Failure to start a new core does not undo that change.
    bool
    revoke_lan_pairings(std::optional<std::string_view> client_uuid) {
      std::lock_guard pairing_lock(pairing_mutex);
      if (!ensure_devices_adopted()) return false;
      lan_enrollment.clear_approvals(client_uuid);
      auto grants = authorizer->devices();
      if (client_uuid) {
        std::erase_if(grants, [&](const auto &device) { return device.id != *client_uuid; });
      }
      if (!grants.empty()) {
        {
          std::lock_guard lock(service_mutex);
          if (!close_for_refresh_locked()) return false;
        }
        for (const auto &device : grants) {
          if (!authorizer->revoke(device.id).success) return false;
        }
      }
      restart_with_current_pairings(start_reason_e::on_demand);
      return true;
    }

  }  // namespace

  std::recursive_mutex &paired_enrollment_mutex() { return pairing_mutex; }

  std::optional<lan_challenge_t>
  issue_lan_challenge(const lan_client_identity_t &identity) {
    std::lock_guard pairing_lock(pairing_mutex);
    if (!nvhttp::client_certificate_matches(identity.uuid, identity.certificate_sha256) ||
        !ensure_devices_adopted() || !restart_with_current_pairings(start_reason_e::on_demand)) return std::nullopt;
    {
      std::lock_guard lock(service_mutex);
      std::string ignored;
      if (!enabled_locked() || !runtime.running(ignored)) return std::nullopt;
    }
    return lan_enrollment.issue(identity);
  }

  std::optional<lan_enrollment_result_t>
  complete_lan_enrollment(const lan_client_identity_t &identity, const lan_bytes_t &challenge,
    const lan_bytes_t &client_public_key, const lan_bytes_t &proof, std::string &approval_code, std::string *new_approval_id) {
    if (new_approval_id) new_approval_id->clear();
    std::lock_guard pairing_lock(pairing_mutex);
    if (!nvhttp::client_certificate_matches(identity.uuid, identity.certificate_sha256) ||
        !ensure_devices_adopted() || !restart_with_current_pairings(start_reason_e::on_demand)) return std::nullopt;
    {
      std::lock_guard lock(service_mutex);
      std::string ignored;
      if (!enabled_locked() || !runtime.running(ignored)) return std::nullopt;
    }
    auto candidate = lan_enrollment.complete(identity, challenge, client_public_key, proof);
    if (!candidate) return std::nullopt;
    // Pairing mutations and this commit use the same outer lock. Both the
    // mTLS identity and enabled pairing were rechecked above under that lock.
    const auto devices = authorizer->devices();
    const bool already_enrolled = std::any_of(devices.begin(), devices.end(), [&](const auto &device) {
      return device.id == identity.uuid;
    });
    if (!already_enrolled && !nvhttp::consume_recent_pairing(identity.uuid)) {
      const auto request = lan_enrollment.request_approval(*candidate, challenge);
      if (!request) return std::nullopt;
      if (!request->approved) {
        const auto id = format_lan_hex(request->request_id);
        approval_code = id.substr(0, 8);
        // Repeated proofs use new challenges but retain the original request ID.
        if (new_approval_id && request->request_id == challenge) *new_approval_id = id;
        return std::nullopt;
      }
    }
    const auto authorized = authorizer->authorize_proven_lan(*candidate);
    if (!authorized.success) return std::nullopt;
    lan_enrollment.clear_approvals(identity.uuid);
    std::lock_guard lock(service_mutex);
    std::string ignored;
    if (!enabled_locked() || !running_host_key || !runtime.running(ignored)) return std::nullopt;
    const auto &host_ip = settings->virtual_ip;
    const auto last_dot = host_ip.rfind('.');
    if (last_dot == std::string::npos || host_ip.substr(last_dot + 1) != "1" ||
        settings->network_name.empty()) return std::nullopt;
    return lan_enrollment_result_t {
      settings->network_name,
      core_config::key_hex(*running_host_key),
      host_ip,
      host_ip.substr(0, last_dot + 1) + std::to_string(lan_client_octet(identity.certificate_sha256)),
      discovery_peers(),
      net::map_port(nvhttp::PORT_HTTP),
    };
  }

  std::optional<lan_approval_t>
  pending_lan_approval(std::string_view uuid) {
    std::lock_guard pairing_lock(pairing_mutex);
    const auto pending = lan_enrollment.pending_approval(uuid);
    if (!pending || !nvhttp::client_certificate_matches(pending->identity.uuid, pending->identity.certificate_sha256)) return std::nullopt;
    return pending;
  }

  bool
  approve_lan_enrollment(std::string_view uuid, const lan_bytes_t &request_id) {
    std::lock_guard pairing_lock(pairing_mutex);
    const auto pending = pending_lan_approval(uuid);
    return pending && pending->request_id == request_id && lan_enrollment.approve(uuid, request_id);
  }

  pairing_update_e
  set_lan_pairing_enabled(const std::string &client_uuid, bool enabled) {
    std::lock_guard pairing_lock(pairing_mutex);
    if (!enabled) lan_enrollment.clear_approvals(client_uuid);
    const auto update = [&](bool restore = false) {
      const bool saved = nvhttp::set_client_enabled(client_uuid, enabled);
      const bool restored = !restore || restart_with_current_pairings(start_reason_e::on_demand);
      if (!saved) return pairing_update_e::update_failed;
      return restored ? pairing_update_e::success : pairing_update_e::restore_failed;
    };
    if (nvhttp::is_client_enabled(client_uuid) == enabled) return update(true);

    bool remote_enabled;
    {
      std::lock_guard lock(service_mutex);
      remote_enabled = enabled_locked();
    }
    if (!remote_enabled || !ensure_devices_adopted()) {
      // Keep LAN permissions editable while remote access is unavailable.
      // Startup will still require the exact enabled pairing for every key.
      {
        std::lock_guard lock(service_mutex);
        if (!stop_locked()) return pairing_update_e::close_failed;
      }
      return update();
    }

    const auto grants = authorizer->devices();
    if (std::any_of(grants.begin(), grants.end(), [&](const auto &device) { return device.id == client_uuid; })) {
      std::lock_guard lock(service_mutex);
      if (!close_for_refresh_locked()) return pairing_update_e::close_failed;
    }
    return update(true);
  }

  bool revoke_lan_pairing(std::string_view client_uuid) {
    return revoke_lan_pairings(client_uuid);
  }

  bool revoke_all_lan_pairings() {
    return revoke_lan_pairings(std::nullopt);
  }

  bool
  stop() {
    std::lock_guard pairing_lock(pairing_mutex);
    std::lock_guard lock(service_mutex);
    accepting_settings = false;
    retry_settings.reset();
    retry_changed.notify_all();
    restore_pending = false;
    retry_at.reset();
    healthy_since.reset();
    retry_delay = first_retry_delay;
    lan_enrollment.clear_approvals();
    if (!stop_locked()) return false;
    devices_adopted = false;
    settings.reset();
    pending_defaults.reset();
    return true;
  }

  void
  release_for_host_shutdown() {
    std::lock_guard pairing_lock(pairing_mutex);
    std::lock_guard lock(service_mutex);
    accepting_settings = false;
    runtime.release();
  }

  // Called under pairing_mutex by startup, explicit apply, or a pending retry.
  static settings_result_e
  apply_settings(const settings_t &on_disk, start_reason_e reason) {
    auto next = with_startup_overrides(on_disk);
    // Profile is disk metadata and has no effect on the running core.
    next.profile.clear();
    {
      std::lock_guard lock(service_mutex);
      if (reason == start_reason_e::on_demand && next == settings && !retry_settings) {
        disk_settings = on_disk;
        return settings_result_e::applied;
      }
      const bool changed = settings && *settings != next;
      if (changed &&
          ((!settings->virtual_ip.empty() && next.virtual_ip.empty()) ||
           (!settings->network_name.empty() && next.network_name.empty()) ||
           (!settings->network_secret.empty() && next.network_secret.empty()))) {
        return settings_result_e::invalid;
      }
      // A replacement Sunshine can inherit a core even before it reads its settings.
      if (changed || !next.easytier_enabled) {
        if (!stop_locked()) {
          retry_settings = on_disk;
          return settings_result_e::retry_pending;
        }
        lan_enrollment.clear_approvals();
        restore_pending = false;
        retry_at.reset();
        healthy_since.reset();
        retry_delay = first_retry_delay;
      }
      disk_settings = on_disk;
      settings = std::move(next);
      if (!enabled_locked()) return settings_result_e::applied;
    }
    if (!ensure_devices_adopted()) {
      std::string message;
      {
        std::lock_guard lock(service_mutex);
        message = last_error;
      }
      BOOST_LOG(warning) << "Remote connection failed to start: " << message;
    } else if (restart_with_current_pairings(reason == start_reason_e::startup ? reason : start_reason_e::required_restart)) {
      return settings_result_e::applied;
    }
    // Initialization may have generated and persisted credentials before launch failed.
    retry_settings = disk_settings;
    return settings_result_e::retry_pending;
  }

  static settings_result_e
  load_and_apply(bool startup) {
    std::lock_guard lock(pairing_mutex);
    if (startup) {
      accepting_settings = true;
    } else if (!accepting_settings) {
      return settings_result_e::unavailable;
    }
    const auto candidate = load_settings(startup, pending_defaults ? &*pending_defaults : nullptr);
    if (!candidate) {
      if (startup) {
        std::lock_guard service_lock(service_mutex);
        stop_locked();
      }
      return settings_result_e::invalid;
    }
    pending_defaults.reset();
    auto result = apply_settings(*candidate, startup ? start_reason_e::startup : start_reason_e::on_demand);
    if (result != settings_result_e::invalid) {
      if (result == settings_result_e::applied) {
        retry_settings.reset();
      }
      retry_changed.notify_all();
    }
    return result;
  }

  settings_result_e start_if_enabled() { return load_and_apply(true); }
  settings_result_e reload_settings() { return load_and_apply(false); }

  void retry_failed_settings(std::stop_token stop) {
    std::unique_lock lock(pairing_mutex);
    auto delay = 1s;
    while (!stop.stop_requested() && retry_changed.wait(lock, stop, [] { return retry_settings.has_value(); })) {
      const auto candidate = *retry_settings;
      if (retry_changed.wait_for(lock, stop, delay, [&] { return retry_settings != candidate; })) {
        delay = 1s;
        continue;
      }
      if (stop.stop_requested()) {
        break;
      }
      if (apply_settings(candidate, start_reason_e::required_restart) == settings_result_e::retry_pending) {
        delay = std::min(delay * 2, 30s);
      } else {
        retry_settings.reset();
        delay = 1s;
      }
    }
  }

  void
  check_runtime(steady_clock::time_point (*clock)()) {
    std::lock_guard pairing_lock(pairing_mutex);
    // Applying accepted settings owns recovery while a settings change is pending.
    if (retry_settings) return;
    const auto now = clock();
    {
      std::lock_guard lock(service_mutex);
      if (!enabled_locked() || (!running_host_key && !restore_pending)) return;
      std::string error;
      const auto state = runtime.process_state(error);
      if (state == easytier::process_state_e::running) {
        if (!healthy_since) healthy_since = now;
        if (now - *healthy_since >= 60s) retry_delay = first_retry_delay;
        return;
      }
      healthy_since.reset();
      // A failed query does not establish that the current core has exited.
      if (state == easytier::process_state_e::unknown) return;
      restore_pending = true;
      if (!retry_at) {
        schedule_recovery_locked(now);
        return;
      }
      if (now < *retry_at) return;
    }

    // Read current pairings on each attempt and confirm the previous job has
    // exited before starting another core.
    if (ensure_devices_adopted() && restart_with_current_pairings(start_reason_e::required_restart)) {
      BOOST_LOG(info) << "EasyTier restart launched";
      return;
    }
    std::lock_guard lock(service_mutex);
    schedule_recovery_locked(clock());
  }

  void
  supervise_runtime(std::stop_token stop) {
    std::mutex wait_mutex;
    std::unique_lock wait_lock(wait_mutex);
    std::condition_variable_any wakeup;
    while (!stop.stop_requested()) {
      wakeup.wait_for(wait_lock, stop, 1s, [] { return false; });
      if (!stop.stop_requested()) check_runtime(steady_clock::now);
    }
  }

  bool
  enabled() {
    std::lock_guard lock(service_mutex);
    return enabled_locked();
  }

}  // namespace remote_connect
