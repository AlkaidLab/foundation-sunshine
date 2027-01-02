#include "service.h"
#include "device_authorization.h"
#include "device_record_store.h"
#include "easytier.h"
#include "host_key.h"
#include "observations.h"
#include "peer_name.h"
#include "peer_url.h"
#include "protected_file.h"
#include "settings.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cctype>
#include <condition_variable>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>
#include <vector>

#include <openssl/rand.h>

#include "src/config.h"
#include "src/confighttp/credentials.h"
#include "src/logging_severity.h"
#include "src/network.h"
#include "src/nvhttp.h"
#include "src/tray/tray_state.h"

namespace remote_connect {
  namespace {
    using namespace std::chrono_literals;
    using steady_clock = std::chrono::steady_clock;
    constexpr auto first_retry_delay = 2s;
    constexpr auto tunnel_provider = "EasyTier";

    // Serialize runtime ownership, settings and authorization transactions.
    // The authorizer calls its effects synchronously under this same outer lock.
    // Readers never need to wait for the core to acknowledge a change.
    std::recursive_mutex pairing_mutex;
    std::atomic_bool enrollment_enabled { false };
    std::atomic<std::shared_ptr<const status_t>> published_status;
    lan_enrollment_t lan_enrollment;
    // The tray has one notification slot. Its ID protects any newer PIN or unrelated notification.
    struct approval_notice_t {
      std::string uuid;
      lan_bytes_t request_id;
      std::uint64_t notification_id;
    };
    std::optional<approval_notice_t> approval_notice;

    void
    refresh_approval_notice_locked() {
      if (!approval_notice) return;
      const auto pending = pending_lan_approval(approval_notice->uuid);
      if (pending && pending->request_id == approval_notice->request_id) return;
      const auto id = approval_notice->notification_id;
      approval_notice.reset();
      tray_state::clear_notification_if(id);
    }

    void
    clear_approvals_locked(std::optional<std::string_view> uuid = std::nullopt) {
      lan_enrollment.clear_approvals(uuid);
      refresh_approval_notice_locked();
    }

    // Under pairing_mutex. Keep the most recent approval across credential delivery,
    // so a late undo cannot revoke another request for the same paired device.
    std::map<std::string, approval_receipt_t, std::less<>> approved_enrollments;
    easytier::runtime_t runtime;
    std::uint64_t core_generation = 0;  // Guarded by pairing_mutex across starts and adoptions.
    std::string last_error;
    std::optional<host_key::public_key_t> running_host_key;
    // Only the public half is retained. Never add an invitation to the device record.
    std::optional<core_config::invitation_t> active_invite;
    bool invite_used = false;  // Once per invitation, not once per polling proof.
    steady_clock::time_point invite_deadline;
    std::string invite_address;
    std::optional<settings_t> settings;
    settings_t disk_settings;
    // Guarded by pairing_mutex. Only uncommitted, generated identity fields are set.
    std::optional<settings_t> pending_defaults;
    // The retry worker only consumes explicitly accepted settings, never a later file edit.
    std::optional<settings_t> retry_settings;
    std::uint64_t retry_generation = 0;
    std::condition_variable_any retry_changed;
    bool accepting_settings = false;
    bool restore_pending = false;
    // A startup with unreadable settings could not confirm that the previous
    // core exited. The supervisor keeps retrying the stop until it is gone.
    bool stop_pending = false;
    std::optional<steady_clock::time_point> retry_at;
    std::optional<steady_clock::time_point> healthy_since;
    auto retry_delay = first_retry_delay;

    void
    queue_retry_settings(const settings_t &candidate) {
      retry_settings = candidate;
      ++retry_generation;
    }

    void
    clear_retry_settings() {
      if (!retry_settings) return;
      retry_settings.reset();
      ++retry_generation;
    }

    // The active record is adopted before the core starts. The pairing
    // mutex protects its adoption and all grant or pairing changes.
    std::filesystem::path adopted_record_path;
    bool devices_adopted = false;

    void
    publish_status_locked();

    void
    replace_settings_locked(std::optional<settings_t> next) {
      settings = std::move(next);
      enrollment_enabled.store(settings && settings->easytier_enabled);
    }

    bool
    has_startup_override(const char *key) {
      const auto &overrides = config::startup_overrides();
      const auto it = overrides.find(key);
      return it != overrides.end() && !it->second.empty();
    }

    bool
    network_identity_overridden() {
      return has_startup_override("remote_connect_virtual_ip") || has_startup_override("remote_connect_network_name") ||
             has_startup_override("remote_connect_network_secret");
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
    random_network_name() {
      static constexpr std::string_view alphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
      constexpr std::size_t minimum_name_length = 16;
      constexpr std::size_t maximum_name_length = 24;
      constexpr std::size_t name_length_count = maximum_name_length - minimum_name_length + 1;
      constexpr unsigned char accepted_length_byte_limit =
        256 - (256 % name_length_count);
      constexpr std::size_t random_bytes_per_batch = 32;
      constexpr unsigned char accepted_byte_limit =
        256 - (256 % alphabet.size());

      std::array<unsigned char, 1> length_byte {};
      do {
        if (RAND_bytes(length_byte.data(), static_cast<int>(length_byte.size())) != 1) {
          throw std::runtime_error("Unable to generate secure random data");
        }
      } while (length_byte[0] >= accepted_length_byte_limit);
      const auto name_length = minimum_name_length + (length_byte[0] % name_length_count);

      std::string result;
      result.reserve(name_length);
      while (result.size() < name_length) {
        std::array<unsigned char, random_bytes_per_batch> bytes {};
        if (RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1) {
          throw std::runtime_error("Unable to generate secure random data");
        }

        for (const auto byte : bytes) {
          if (byte >= accepted_byte_limit) continue;
          result.push_back(alphabet[byte % alphabet.size()]);
          if (result.size() == name_length) break;
        }
      }
      return result;
    }

    std::string
    random_virtual_ip(std::string_view previous = {}) {
      for (int attempt = 0; attempt < 64; ++attempt) {
        const auto seed = random_hex(2);
        const auto octet_b = 64 + (std::stoul(seed.substr(0, 2), nullptr, 16) % 64);
        const auto octet_c = std::stoul(seed.substr(2, 2), nullptr, 16);
        const auto candidate = "100." + std::to_string(octet_b) + "." + std::to_string(octet_c) + ".1";
        if (candidate != previous && !easytier::virtual_subnet_conflicts(candidate)) return candidate;
      }
      throw std::runtime_error("Unable to find a remote virtual subnet that does not overlap an active local network");
    }

    std::vector<std::string>
    discovery_peers(std::string_view custom_peer, const std::vector<std::string> &custom_backup_peers) {
      std::vector<std::string> peers;
      if (custom_peer.empty()) return peers;
      peers.reserve(1 + custom_backup_peers.size());
      peers.emplace_back(custom_peer);
      peers.insert(peers.end(), custom_backup_peers.begin(), custom_backup_peers.end());
      return peers;
    }

    enrollment_t
    current_enrollment() {
      return {
        settings->virtual_ip,
        settings->network_name,
        settings->network_secret,
        discovery_peers(settings->custom_peer, settings->custom_backup_peers),
        false,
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
          generated.network_name = settings->network_name = random_network_name();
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
    launch_locked(const std::vector<std::string> &authorized_client_keys) {
      if (!runtime.available()) {
        last_error = easytier::installation_required_error;
        return false;
      }
      if (!ensure_config_locked()) return false;
      host_key::key_pair_t host_key;
      if (!ensure_host_key_locked(host_key)) return false;
      const auto enrollment = current_enrollment();
      const bool started = runtime.start(
        enrollment,
        host_key,
        authorized_client_keys,
        config::nvhttp.sunshine_name,
        last_error
      );
      if (started) {
        ++core_generation;
        running_host_key = host_key.public_key;
        restore_pending = false;
        retry_at.reset();
        healthy_since.reset();
        last_error.clear();
      }
      return started;
    }

    bool
    refresh_keys_locked(const std::vector<std::string> &keys, std::string &error,
                        const std::optional<core_config::invitation_t> &invite = std::nullopt) {
      const auto start = steady_clock::now();
      const auto refreshed = runtime.update_authorized_keys(keys, error, invite);
      metrics::operation(metrics::action_e::credential_refresh, refreshed, start);
      return refreshed;
    }

    void
    forget_invite_locked() {
      if (active_invite) {
        nvhttp::cancel_pending_invite(active_invite->public_key_hex);
        lan_enrollment.clear_invite_approvals(active_invite->public_key_hex);
        refresh_approval_notice_locked();
        active_invite.reset();
      }
    }

    bool
    stop_locked() {
      if (runtime.stop()) {
        forget_invite_locked();
        running_host_key.reset();
        last_error.clear();
        stop_pending = false;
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
      restore_pending = enabled() &&
                        (restore_pending || was_running || !state_error.empty());
      return true;
    }

    // A service core that this process failed to adopt still holds the old
    // key set, and without a handle its state reads as
    // stopped. Confirm that it is gone before a withdrawal is committed.
    bool
    untracked_core_gone_locked() {
      std::string error;
      const auto state = runtime.process_state(error);
      return state == easytier::process_state_e::running || state == easytier::process_state_e::exited ||
             close_for_refresh_locked();
    }

    std::filesystem::path
    device_record_path() {
      return easytier::state_directory() / "remote-devices.json";
    }

    bool
    device_permitted(const credential_transaction::device_t &device) {
      if (!nvhttp::client_certificate_matches(device.id, device.gamestream_certificate_sha256)) return false;
      return !settings || std::find(settings->disabled_clients.begin(), settings->disabled_clients.end(), device.id) == settings->disabled_clients.end();
    }

    // These effects run inside the authorizer. Do not re-enter it here.
    device_authorization_effects_t
    authorization_effects() {
      device_authorization_effects_t effects;
      effects.persist = [](const credential_transaction::record_t &record) {
        return device_record_store::store(device_record_path(), record);
      };
      effects.apply = [](const std::vector<std::string> &keys) {
        std::string state_error;
        // An already stopped core takes its authorization set on the next start.
        if (!runtime.running(state_error)) {
          if (state_error.empty()) return true;
        }
        const bool withdrawing_invite = active_invite &&
          (steady_clock::now() >= invite_deadline || std::time(nullptr) >= active_invite->expiry_unix);
        if (withdrawing_invite) {
          if (!invite_used && invite_deadline != steady_clock::time_point::min()) {
            metrics::record({ metrics::action_e::invite_expired, metrics::method_e::invite });
          }
          // Exclude the key now, but keep its ID for retry until the reload or stop is confirmed.
          invite_deadline = steady_clock::time_point::min();
        }
        if (state_error.empty() && refresh_keys_locked(keys, state_error, withdrawing_invite ? std::nullopt : active_invite)) {
          if (withdrawing_invite) forget_invite_locked();
          return true;
        }
        if (!state_error.empty()) {
          BOOST_LOG(warning) << "Unable to hot-update EasyTier credentials: " << state_error << "; restarting the runtime";
        }
        // Once the old core is gone it can no longer admit a revoked key.
        // Finish the transaction before restarting with the committed set.
        restore_pending = enabled();
        return stop_locked();
      };
      effects.permits = device_permitted;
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

    bool
    withdraw_invite_locked() {
      if (!active_invite) {
        return true;
      }
      const auto keys = authorizer->authorized_keys();
      std::string error;
      if (keys && refresh_keys_locked(*keys, error)) {
        forget_invite_locked();
        return true;
      }
      // An unacknowledged write may have left either credential set live.
      restore_pending = enabled();
      invite_deadline = steady_clock::time_point::min();
      return stop_locked();
    }

    // Preserve unrelated edits in the saved, active and pending settings.
    bool
    clear_revoked_preferences(std::optional<std::string_view> client_uuid) {
      const auto remove_revoked = [&](settings_t &snapshot) {
        return std::erase_if(snapshot.disabled_clients, [&](const auto &uuid) {
          return !client_uuid || uuid == *client_uuid;
        });
      };
      auto saved_settings = load_settings(false, pending_defaults ? &*pending_defaults : nullptr);
      // A device record can outlive its settings file. There is no pause
      // preference to remove in that case, but a read error must be retried.
      std::error_code ec;
      const bool saved = saved_settings
                           ? !remove_revoked(*saved_settings) || save_settings(*saved_settings)
                           : !std::filesystem::exists(easytier::state_directory() / "remote-connect.json", ec) && !ec;
      if (client_uuid) approved_enrollments.erase(std::string(*client_uuid));
      else approved_enrollments.clear();
      remove_revoked(disk_settings);
      if (settings) {
        remove_revoked(*settings);
      }
      if (retry_settings) {
        remove_revoked(*retry_settings);
      }
      return saved;
    }

    // Reads the device record and recovers one a crash left mid-transaction.
    bool
    ensure_devices_adopted(std::optional<std::string> *recovered_revoke = nullptr) {
      const auto path = device_record_path();
      const auto refuse = [](const std::string &message) {
        devices_adopted = false;
        last_error = stop_locked() ? message : message + "; unable to confirm EasyTier process exit";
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
        if (!close_for_refresh_locked()) return false;
      }
      // Recovery consumes the durable target. Keep it retriable if the
      // paused-device preference cannot be removed yet.
      if (loaded.record.revoke_target && !clear_revoked_preferences(*loaded.record.revoke_target)) {
        return refuse("Unable to remove revoked device from remote access preferences");
      }
      const auto adopted = authorizer->adopt(loaded.record);
      if (!adopted.success) return refuse(adopted.error);
      if (recovered_revoke) *recovered_revoke = loaded.record.revoke_target;
      adopted_record_path = path;
      devices_adopted = true;
      return true;
    }

    enum class start_reason_e { startup, required_restart, on_demand, recovery };

    void
    note_exit_locked(easytier::process_state_e state) {
      if (!restore_pending && state == easytier::process_state_e::exited) {
        metrics::record({ metrics::action_e::core_exit, metrics::method_e::unknown, false });
      }
      restore_pending = true;
    }

    // The caller owns pairing_mutex, so the pairing snapshot cannot change
    // during start.
    bool
    restart_with_current_pairings(start_reason_e reason) {
      const bool initial_start = reason == start_reason_e::startup;
      if (!enabled()) {
        return true;
      }
      if (reason == start_reason_e::on_demand) {
        if (!restore_pending && !running_host_key) {
          return true;
        }
        if (retry_at) {
          return false;
        }
      }
      if (reason != start_reason_e::required_restart && !restore_pending && running_host_key) {
        std::string error;
        const auto state = runtime.process_state(error);
        if (state == easytier::process_state_e::running) {
          return true;
        }
        // The child can exit after launch returns. Preserve the restore
        // intent across stop_locked() clearing its old public key.
        note_exit_locked(state);
      }
      // Count one attempt, whether the supervisor or an incoming request noticed the exit.
      const bool recovery = reason == start_reason_e::recovery || (reason == start_reason_e::on_demand && restore_pending);
      const auto start = steady_clock::now();
      const auto finish = [&](bool success) {
        metrics::operation(recovery ? metrics::action_e::core_recovery : metrics::action_e::core_start, success, start);
        return success;
      };
      if (reason == start_reason_e::recovery && !ensure_devices_adopted()) return finish(false);
      auto keys = authorizer->authorized_keys();
      if (!keys) {
        if (initial_start) stop_locked();
        return finish(false);
      }
      if (!initial_start && !stop_locked()) return finish(false);
      if (launch_locked(*keys)) return finish(true);
      if (initial_start) {
        auto startup_error = last_error;
        if (stop_locked()) last_error = std::move(startup_error);
      }
      BOOST_LOG(warning) << "Remote connection failed to start: " << last_error;
      return finish(false);
    }

    void
    schedule_recovery_locked(steady_clock::time_point now) {
      retry_at = now + retry_delay;
      BOOST_LOG(warning) << "Retrying EasyTier in " << retry_delay.count() << " seconds";
      retry_delay = std::min(retry_delay * 2, 60s);
    }

    // A running core applies the reduced key set as part of the revocation.
    // Without an adopted handle, or when the state is unknown, confirm that
    // no core still runs before committing.
    bool
    revoke_lan_pairings(std::optional<std::string_view> client_uuid, bool keep_pairing = false) {
      std::lock_guard pairing_lock(pairing_mutex);
      if (!ensure_devices_adopted()) return false;
      if (!client_uuid && !withdraw_invite_locked()) {
        return false;
      }
      clear_approvals_locked(client_uuid);
      auto grants = authorizer->devices();
      if (client_uuid) {
        std::erase_if(grants, [&](const auto &device) { return device.id != *client_uuid; });
      }
      boost::function<bool()> cleanup;
      if (keep_pairing) {
        // Re-enrollment reuses the LAN UUID. Keep the transaction open
        // until its old pause preference has been durably removed.
        cleanup = [client_uuid] { return clear_revoked_preferences(client_uuid); };
      }
      if (!grants.empty()) {
        if (!untracked_core_gone_locked()) {
          return false;
        }
        for (const auto &device : grants) {
          if (!authorizer->revoke(device.id, cleanup).success) {
            // A failed acknowledgement can follow a durable withdrawal.
            publish_status_locked();
            return false;
          }
        }
      }
      if (!keep_pairing && !clear_revoked_preferences(client_uuid)) {
        BOOST_LOG(warning) << "Unable to remove revoked devices from the remote access preferences";
      }
      publish_status_locked();
      restart_with_current_pairings(start_reason_e::on_demand);
      return true;
    }

  }  // namespace

  std::recursive_mutex &paired_enrollment_mutex() { return pairing_mutex; }

  std::optional<lan_access::tunnel_scope_t>
  tunnel_scope() {
    std::lock_guard pairing_lock(pairing_mutex);
    std::string ignored;
    if (!enabled() || !running_host_key || !settings || !runtime.running(ignored)) return std::nullopt;
    boost::system::error_code parse_error;
    const auto host = boost::asio::ip::make_address_v4(settings->virtual_ip, parse_error);
    if (parse_error) return std::nullopt;
    return lan_access::tunnel_scope_t { host, runtime.device_name(), tunnel_provider };
  }

  static std::string
  device_address(const std::string &host, const lan_bytes_t &certificate) {
    return host.substr(0, host.rfind('.') + 1) + std::to_string(lan_client_octet(certificate));
  }

  bool
  allows_stream(std::string_view local, std::string_view peer, const std::string &client_uuid) {
    std::lock_guard pairing_lock(pairing_mutex);
    // A failed process query must not turn a tunnel request into a LAN request.
    const auto &host = settings ? settings->virtual_ip : disk_settings.virtual_ip;
    if (host.empty() || local != host) return true;
    if (!accepting_settings || !enabled() || !running_host_key || retry_settings || stop_pending || restore_pending ||
        client_uuid.empty() || !devices_adopted || !authorizer->ready()) return false;
    const auto device = authorizer->device(client_uuid);
    if (!device || !device_permitted(*device) || peer != device_address(host, device->gamestream_certificate_sha256)) return false;
    std::string error;
    return runtime.running(error);
  }

  std::optional<pairing_invite_t>
  issue_pairing_invite() {
    std::lock_guard pairing_lock(pairing_mutex);
    std::string error;
    if (!accepting_settings || !enabled() || !settings || retry_settings || !running_host_key ||
        !runtime.running(error) || !confighttp::credentials_exist()) {
      return std::nullopt;
    }
    const auto keys = authorizer->authorized_keys();
    const auto key = host_key::generate();
    const auto &host = settings->virtual_ip;
    if (!keys || !key || !host.ends_with(".1")) {
      return std::nullopt;
    }
    std::set<unsigned int> reserved;
    for (const auto &device : authorizer->devices()) {
      reserved.insert(lan_client_octet(device.gamestream_certificate_sha256));
    }
    unsigned int octet = 254;
    while (reserved.contains(octet)) {
      --octet;
    }
    if (octet < 2) {
      return std::nullopt;
    }

    constexpr auto lifetime = 300s;
    const auto expires = std::time(nullptr) + lifetime.count();
    auto address = host.substr(0, host.size() - 1) + std::to_string(octet);
    lan_enrollment_result_t config {
      settings->network_name, core_config::key_hex(*running_host_key),
      core_config::key_hex(key->public_key), core_config::key_hex(key->private_key),
      host, address, discovery_peers(settings->custom_peer, settings->custom_backup_peers),
      false, net::map_port(nvhttp::PORT_HTTP),
    };
    // The replacement key set omits the old invitation. Keep its cancellation ID
    // until the core confirms that set, or withdrawal confirms a clean key set or stop.
    core_config::invitation_t next_invite { config.client_public_key, expires };
    if (!refresh_keys_locked(*keys, error, next_invite)) {
      // Even a first publication may have reached the core before its acknowledgement failed.
      if (!active_invite) active_invite = std::move(next_invite);
      withdraw_invite_locked();
      return std::nullopt;
    }
    if (active_invite && !invite_used) {
      const bool expired = steady_clock::now() >= invite_deadline || std::time(nullptr) >= active_invite->expiry_unix;
      metrics::record({ expired ? metrics::action_e::invite_expired : metrics::action_e::invite_replaced, metrics::method_e::invite });
    }
    forget_invite_locked();
    invite_used = false;
    active_invite = std::move(next_invite);
    invite_address = std::move(address);
    invite_deadline = steady_clock::now() + lifetime;
    metrics::record({ metrics::action_e::invite_created, metrics::method_e::invite });
    return pairing_invite_t { std::move(config), expires };
  }

  std::string
  pairing_invite_id(const connection_source_t &source) {
    if (source.kind != source_kind_e::overlay || source.provider != tunnel_provider) return {};
    std::lock_guard pairing_lock(pairing_mutex);
    if (!active_invite || source.address != invite_address || steady_clock::now() >= invite_deadline ||
        std::time(nullptr) >= active_invite->expiry_unix) {
      return {};
    }
    return active_invite->public_key_hex;
  }

  bool
  cancel_pairing_invite(std::string_view public_key) {
    std::lock_guard pairing_lock(pairing_mutex);
    if (!active_invite || active_invite->public_key_hex != public_key) return true;
    if (!withdraw_invite_locked()) return false;
    metrics::record({ metrics::action_e::invite_cancelled, metrics::method_e::invite });
    return true;
  }

  std::optional<lan_challenge_t>
  issue_lan_challenge(const lan_client_identity_t &identity) {
    std::lock_guard pairing_lock(pairing_mutex);
    if (!nvhttp::client_certificate_matches(identity.uuid, identity.certificate_sha256) ||
        !ensure_devices_adopted() || !restart_with_current_pairings(start_reason_e::on_demand)) {
      return std::nullopt;
    }
    std::string ignored;
    if (!enabled() || !runtime.running(ignored)) {
      return std::nullopt;
    }
    return lan_enrollment.issue(identity);
  }

  std::optional<lan_enrollment_result_t>
  complete_lan_enrollment(const lan_client_identity_t &identity, const lan_bytes_t &challenge,
    const lan_bytes_t &client_public_key, const lan_bytes_t &proof, std::string &approval_code,
    std::string *new_approval_id, bool refresh_only, bool *grant_revoked) {
    if (grant_revoked) *grant_revoked = false;
    approval_code.clear();
    if (new_approval_id) new_approval_id->clear();
    std::lock_guard pairing_lock(pairing_mutex);
    if (!nvhttp::client_certificate_matches(identity.uuid, identity.certificate_sha256) ||
        !ensure_devices_adopted() || !restart_with_current_pairings(start_reason_e::on_demand)) {
      return std::nullopt;
    }
    std::string ignored;
    if (!enabled() || !runtime.running(ignored)) {
      return std::nullopt;
    }
    if (!identity.source.invite_id.empty() && identity.source.invite_id != pairing_invite_id(identity.source)) return std::nullopt;
    auto candidate = lan_enrollment.complete(identity, challenge, client_public_key, proof);
    if (!candidate) return std::nullopt;
    // Pairing mutations and this commit use the same outer lock. Both the
    // mTLS identity and enabled pairing were rechecked above under that lock.
    auto credential = authorizer->device(identity.uuid);
    // A saved client can outlive a revoked grant. Refresh must not open a new approval.
    if (refresh_only && !credential) {
      if (grant_revoked) *grant_revoked = true;
      return std::nullopt;
    }
    if (credential && credential->gamestream_certificate_sha256 != identity.certificate_sha256) return std::nullopt;
    const auto method = enrollment_method(identity.source);
    if (method == metrics::method_e::invite && !invite_used) {
      invite_used = true;
      metrics::record({ metrics::action_e::invite_used, method });
    }
    const bool first_grant = !credential;
    if (!credential) {
      const auto request = lan_enrollment.request_approval(*candidate, challenge);
      if (!request) return std::nullopt;
      // Only a successful PIN handshake with explicit local-panel consent can satisfy this approval.
      auto pairing_id = !request->approved && method == metrics::method_e::invite ?
                          nvhttp::consume_invite_consent(identity.uuid, identity.source.invite_id) : std::string {};
      if (!pairing_id.empty()) {
        if (!approve_lan_enrollment(identity.uuid, request->request_id)) return std::nullopt;
        approved_enrollments.at(identity.uuid).pairing_id = std::move(pairing_id);
      }
      else if (!request->approved) {
        const auto id = format_lan_hex(request->request_id);
        approval_code = id.substr(0, 8);
        // Repeated proofs use new challenges but retain the original request ID.
        if (request->request_id == challenge) {
          metrics::record({ metrics::action_e::approval_requested, method });
          approved_enrollments.erase(identity.uuid);
          if (new_approval_id) *new_approval_id = id;
        }
        return std::nullopt;
      }
    }
    if (!credential || !credential->has_key_pair()) {
      const auto generated = host_key::generate();
      if (!generated) {
        if (first_grant) metrics::record({ metrics::action_e::enrollment_failed, method });
        return std::nullopt;
      }
      credential = credential_transaction::device_t {
        identity.uuid,
        generated->public_key,
        identity.certificate_sha256,
        generated->private_key,
      };
    }
    const auto authorized = authorizer->authorize_proven_lan(*candidate, *credential);
    // Count the host grant, not every later download of an existing credential.
    if (first_grant) metrics::record({ authorized.success ? metrics::action_e::enrollment_success : metrics::action_e::enrollment_failed, method });
    publish_status_locked();
    if (!authorized.success) return std::nullopt;
    clear_approvals_locked(identity.uuid);
    if (!restart_with_current_pairings(start_reason_e::on_demand)) {
      return std::nullopt;
    }
    if (!enabled() || !running_host_key || !runtime.running(ignored)) {
      return std::nullopt;
    }
    const auto &host_ip = settings->virtual_ip;
    const auto last_dot = host_ip.rfind('.');
    if (last_dot == std::string::npos || host_ip.substr(last_dot + 1) != "1" ||
        settings->network_name.empty()) return std::nullopt;
    if (active_invite && identity.source.invite_id == active_invite->public_key_hex) {
      // The completion response still travels over the temporary connection.
      invite_deadline = std::min(invite_deadline, steady_clock::now() + 15s);
    }
    return lan_enrollment_result_t {
      settings->network_name,
      core_config::key_hex(*running_host_key),
      core_config::key_hex(credential->easytier_public_key),
      core_config::key_hex(credential->easytier_private_key),
      host_ip,
      device_address(host_ip, identity.certificate_sha256),
      discovery_peers(settings->custom_peer, settings->custom_backup_peers),
      false,
      net::map_port(nvhttp::PORT_HTTP),
    };
  }

  std::optional<lan_approval_t>
  pending_lan_approval(std::string_view uuid) {
    // Listing is advisory. Approval rechecks the request under pairing_mutex.
    const auto pending = lan_enrollment.pending_approval(uuid);
    if (!pending || !nvhttp::client_certificate_matches(pending->identity.uuid, pending->identity.certificate_sha256)) return std::nullopt;
    return pending;
  }

  void
  notify_lan_approval(const std::string &uuid, const lan_bytes_t &request_id, const std::string &title, const std::string &message) {
    std::lock_guard pairing_lock(pairing_mutex);
    // The panel may already have acted while the HTTP handler prepared the notification.
    const auto pending = pending_lan_approval(uuid);
    if (!pending || pending->request_id != request_id) return;
    const auto id = tray_state::set_notification(title, message, "locked", "open_remote-approval/" + format_lan_hex(request_id));
    approval_notice = approval_notice_t { uuid, request_id, id };
  }

  std::optional<approval_receipt_t>
  recent_lan_approval(std::string_view uuid) {
    // Do not block list requests behind a runtime update. A busy host is
    // queried again by the panel, and an explicit retry holds the same lock.
    std::unique_lock lock(pairing_mutex, std::try_to_lock);
    if (!lock) return std::nullopt;
    const auto receipt = approved_enrollments.find(uuid);
    if (receipt == approved_enrollments.end() || receipt->second.undone ||
        steady_clock::now() >= receipt->second.visible_until) return std::nullopt;

    // An invitation may have expired or been withdrawn before delivery.
    // An old receipt on its own must never confirm a grant.
    const auto waiting = lan_enrollment.pending_approval(uuid, true);
    if (waiting) {
      if (!waiting->approved || waiting->request_id != receipt->second.request_id) return std::nullopt;
    } else {
      const auto snapshot = published_status.load();
      if (!snapshot || std::none_of(snapshot->devices.begin(), snapshot->devices.end(),
                         [&](const auto &device) { return device.uuid == uuid; })) return std::nullopt;
    }
    return receipt->second;
  }

  bool
  approve_lan_enrollment(std::string_view uuid, const lan_bytes_t &request_id) {
    std::lock_guard pairing_lock(pairing_mutex);
    // The first POST may have succeeded even if its response never reached the panel.
    if (const auto receipt = recent_lan_approval(uuid)) return receipt->request_id == request_id;
    const auto pending = pending_lan_approval(uuid);
    if (!pending || pending->request_id != request_id || !lan_enrollment.approve(uuid, request_id)) return false;
    refresh_approval_notice_locked();
    metrics::record({ metrics::action_e::approval_accepted, enrollment_method(pending->identity.source) });
    approved_enrollments[pending->identity.uuid] = { request_id, pending->identity.source, steady_clock::now() + 3min };
    return true;
  }

  bool
  undo_lan_enrollment(std::string_view uuid, const lan_bytes_t &request_id) {
    std::lock_guard pairing_lock(pairing_mutex);
    const auto receipt = approved_enrollments.find(uuid);
    if (receipt == approved_enrollments.end() || receipt->second.request_id != request_id) return false;
    if (receipt->second.undone) return steady_clock::now() < receipt->second.visible_until;

    // Block a polling client from collecting the approval, even if runtime cleanup fails.
    clear_approvals_locked(uuid);
    if (active_invite && active_invite->public_key_hex == receipt->second.source.invite_id && !withdraw_invite_locked()) return false;
    const auto method = enrollment_method(receipt->second.source);
    if (!revoke_lan_pairings(uuid)) return false;
    metrics::record({ metrics::action_e::approval_undone, method });
    // The revoke removed the approval. Keep only its ID for a lost reply.
    // A new request for this device discards the old acknowledgement.
    approved_enrollments[std::string(uuid)] = { request_id, {}, steady_clock::now() + 3min, true };
    return true;
  }

  pairing_update_e
  set_lan_pairing_enabled(const std::string &client_uuid, bool enabled) {
    std::lock_guard pairing_lock(pairing_mutex);
    if (!enabled) clear_approvals_locked(client_uuid);
    const auto save = [&] {
      const bool saved = nvhttp::set_client_enabled(client_uuid, enabled);
      return saved ? pairing_update_e::success : pairing_update_e::update_failed;
    };
    const bool changed = nvhttp::is_client_enabled(client_uuid) != enabled;
    if (!remote_connect::enabled() || !ensure_devices_adopted()) {
      // Keep LAN permissions editable while remote access is unavailable.
      // Startup will still require the exact enabled pairing for every key.
      if (changed && !stop_locked()) {
        return pairing_update_e::close_failed;
      }
      return save();
    }
    if (!authorizer->device(client_uuid)) return save();
    // Withdraw before disabling, grant only after enabling. pairing_mutex
    // keeps enrollment and recovery from changing the key set in between.
    const bool withdrawing = changed && !enabled;
    if (withdrawing && !untracked_core_gone_locked()) {
      return pairing_update_e::close_failed;
    }
    if (withdrawing && !authorizer->apply_current(client_uuid).success) {
      return pairing_update_e::close_failed;
    }
    const auto saved = save();
    if (saved != pairing_update_e::success) {
      if (withdrawing) {
        // The pairing store restored the old permission. Restore the key too,
        // or leave recovery to the runtime supervisor if the core is unavailable.
        authorizer->apply_current();
        restart_with_current_pairings(start_reason_e::on_demand);
      }
      return saved;
    }
    if (changed && enabled && !authorizer->apply_current().success) return pairing_update_e::restore_failed;
    return restart_with_current_pairings(start_reason_e::on_demand)
             ? pairing_update_e::success : pairing_update_e::restore_failed;
  }

  bool revoke_lan_pairing(std::string_view client_uuid) {
    return revoke_lan_pairings(client_uuid);
  }

  bool revoke_device_access(const std::string &uuid) {
    std::lock_guard pairing_lock(pairing_mutex);
    std::optional<std::string> recovered;
    if (uuid.empty() || !accepting_settings || (retry_settings && retry_settings->reset_pending) ||
        !ensure_devices_adopted(&recovered)) return false;
    if (recovered == uuid) {
      publish_status_locked();
      restart_with_current_pairings(start_reason_e::on_demand);
      return true;
    }
    // A stale device sheet must not cancel a pending first-time enrollment.
    if (!authorizer->device(uuid)) return false;
    return revoke_lan_pairings(uuid, true);
  }

  bool revoke_all_lan_pairings() {
    return revoke_lan_pairings(std::nullopt);
  }

  bool
  stop() {
    std::lock_guard pairing_lock(pairing_mutex);
    accepting_settings = false;
    retry_settings.reset();
    ++retry_generation;
    retry_changed.notify_all();
    restore_pending = false;
    stop_pending = false;
    retry_at.reset();
    healthy_since.reset();
    retry_delay = first_retry_delay;
    clear_approvals_locked();
    approved_enrollments.clear();
    if (!stop_locked()) return false;
    devices_adopted = false;
    replace_settings_locked(std::nullopt);
    published_status.store(nullptr);
    pending_defaults.reset();
    return true;
  }

  void
  release_for_host_shutdown() {
    std::lock_guard pairing_lock(pairing_mutex);
    accepting_settings = false;
    if (withdraw_invite_locked()) {
      runtime.release();
    }
  }

  // A partial identity must not replace an established one,
  // even if the host key file disappeared while the core was running.
  static bool
  clears_network_identity_locked(const settings_t &next) {
    return settings && ((!settings->virtual_ip.empty() && next.virtual_ip.empty()) ||
                         (!settings->network_name.empty() && next.network_name.empty()) ||
                         (!settings->network_secret.empty() && next.network_secret.empty()));
  }

  static bool
  can_save_switch(const settings_t &candidate) {
    const auto next = with_startup_overrides(candidate);
    return !clears_network_identity_locked(next);
  }

  // Under pairing_mutex. The persisted identity and marker let a replacement
  // host finish the same reset without rotating the network a second time.
  static bool
  finish_network_reset(const settings_t &committed) {
    clear_approvals_locked();
    approved_enrollments.clear();
    // Block enrollment even if the service job has not exited yet.
    replace_settings_locked(std::nullopt);
    restore_pending = false;
    retry_at.reset();
    if (!stop_locked()) {
      return false;
    }
    if (network_identity_overridden()) {
      return false;
    }
    const auto matching_settings = [&]() -> std::optional<settings_t> {
      auto latest = load_settings(false);
      if (!latest || !latest->reset_pending || latest->virtual_ip != committed.virtual_ip || latest->network_name != committed.network_name ||
          latest->network_secret != committed.network_secret) return std::nullopt;
      return latest;
    };
    if (!matching_settings() || !ensure_devices_adopted()) return false;
    for (const auto &device : authorizer->devices()) {
      if (!authorizer->revoke(device.id).success) return false;
    }
    // Preserve unrelated edits made while a retry was pending.
    auto latest = matching_settings();
    if (!latest) return false;
    latest->reset_pending = false;
    return save_settings(*latest) || load_settings(false) == latest;
  }

  // A stopped core must not be revived by the supervisor.
  static bool
  stop_for_settings_locked() {
    if (!stop_locked()) return false;
    clear_approvals_locked();
    restore_pending = false;
    retry_at.reset();
    healthy_since.reset();
    retry_delay = first_retry_delay;
    return true;
  }

  // Called under pairing_mutex by startup, explicit apply, or a pending retry.
  static settings_result_e
  apply_settings(settings_t on_disk, start_reason_e reason) {
    if (on_disk.reset_pending) {
      if (!finish_network_reset(on_disk)) {
        queue_retry_settings(on_disk);
        return settings_result_e::retry_pending;
      }
      on_disk.reset_pending = false;
      reason = start_reason_e::required_restart;
    }
    auto next = with_startup_overrides(on_disk);
    if (next.custom_peer.empty()) next.easytier_enabled = false;
    // Profile and legacy peer are metadata and have no effect on the running core.
    next.profile.clear();
    next.peer.clear();
    if (next.easytier_enabled && !confighttp::credentials_exist()) {
      if (!stop_for_settings_locked()) {
        queue_retry_settings(on_disk);
        return settings_result_e::retry_pending;
      }
      next.easytier_enabled = false;
      disk_settings = on_disk;
      replace_settings_locked(std::move(next));
      return settings_result_e::credentials_required;
    }
    const bool same_runtime = settings && settings->easytier_enabled == next.easytier_enabled &&
                              settings->virtual_ip == next.virtual_ip && settings->network_name == next.network_name &&
                              settings->network_secret == next.network_secret && settings->custom_peer == next.custom_peer &&
                              settings->custom_backup_peers == next.custom_backup_peers;
    const bool can_refresh = same_runtime && !retry_settings && reason == start_reason_e::on_demand;
    if (can_refresh && settings->disabled_clients == next.disabled_clients) {
      disk_settings = on_disk;
      replace_settings_locked(std::move(next));
      return settings_result_e::applied;
    }
    if (clears_network_identity_locked(next)) {
      return settings_result_e::invalid;
    }
    // A replacement Sunshine can inherit a core even before it reads its settings.
    const bool changed = settings && !same_runtime;
    if ((changed || !next.easytier_enabled) && !stop_for_settings_locked()) {
      queue_retry_settings(on_disk);
      return settings_result_e::retry_pending;
    }
    disk_settings = on_disk;
    replace_settings_locked(std::move(next));
    if (!enabled()) {
      return settings_result_e::applied;
    }
    if (!ensure_devices_adopted()) {
      BOOST_LOG(warning) << "Remote connection failed to start: " << last_error;
    }
    else if (can_refresh) {
      if (authorizer->apply_current().success && restart_with_current_pairings(start_reason_e::on_demand)) {
        return settings_result_e::applied;
      }
    }
    else if (restart_with_current_pairings(reason == start_reason_e::startup ? reason : start_reason_e::required_restart)) {
      return settings_result_e::applied;
    }
    // Initialization may have generated and persisted credentials before launch failed.
    queue_retry_settings(disk_settings);
    return settings_result_e::retry_pending;
  }

  static settings_result_e
  apply_accepted_settings(const settings_t &candidate, start_reason_e reason = start_reason_e::on_demand) {
    const auto result = apply_settings(candidate, reason);
    if (result == settings_result_e::applied || result == settings_result_e::credentials_required) clear_retry_settings();
    if (result != settings_result_e::invalid) {
      publish_status_locked();
      retry_changed.notify_all();
    }
    return result;
  }

  static settings_result_e
  load_and_apply(bool startup) {
    std::lock_guard lock(pairing_mutex);
    if (startup) {
      accepting_settings = true;
    } else if (!accepting_settings) {
      return settings_result_e::unavailable;
    }
    auto candidate = load_settings(startup, pending_defaults ? &*pending_defaults : nullptr);
    if (!candidate) {
      if (startup) {
        // A core left by the previous instance must not keep serving its old
        // key set while the settings cannot be read. If its exit cannot be
        // confirmed, the supervisor retries the stop.
        stop_pending = !stop_locked();
        // Startup can fail before any settings are accepted. The stored
        // grants must still be listed, so publish a snapshot that only
        // reads the device record.
        publish_status_locked();
      }
      return settings_result_e::invalid;
    }
    pending_defaults.reset();
    return apply_accepted_settings(*candidate, startup ? start_reason_e::startup : start_reason_e::on_demand);
  }

  settings_result_e
  start_if_enabled() {
    return load_and_apply(true);
  }

  settings_result_e
  reload_settings() { return load_and_apply(false); }

  // Called under pairing_mutex. Use the same switch state for the editor's
  // stop precondition and the status it sees, including a pending restart.
  static settings_t
  target_settings_locked() {
    auto target = retry_settings ? with_startup_overrides(*retry_settings) : settings.value_or(disk_settings);
    if (target.custom_peer.empty()) target.easytier_enabled = false;
    return target;
  }

  settings_result_e
  set_enabled(bool enabled) {
    std::lock_guard pairing_lock(pairing_mutex);
    if (!accepting_settings) return settings_result_e::unavailable;
    auto candidate = load_settings(false, pending_defaults ? &*pending_defaults : nullptr);
    if (!candidate) return settings_result_e::invalid;
    candidate->easytier_enabled = enabled;
    const auto effective = with_startup_overrides(*candidate);
    if (effective.easytier_enabled != enabled) return settings_result_e::startup_override;
    if (enabled && effective.custom_peer.empty()) return settings_result_e::custom_peer_required;
    if (enabled && !confighttp::credentials_exist()) {
      // Stop any existing core without accepting the rejected switch or
      // replacing a previously accepted retry with the unsaved candidate.
      if (stop_for_settings_locked()) {
        if (settings) settings->easytier_enabled = false;
        enrollment_enabled.store(false);
      }
      else if (!retry_settings) {
        queue_retry_settings(disk_settings);
        retry_changed.notify_all();
      }
      publish_status_locked();
      return settings_result_e::credentials_required;
    }
    if (!can_save_switch(*candidate) || !save_settings(*candidate)) return settings_result_e::invalid;
    return apply_accepted_settings(*candidate);
  }

  settings_result_e
  set_custom_peer(std::string peer) {
    std::vector<std::string> peers;
    if (!peer.empty()) peers.push_back(std::move(peer));
    return set_custom_peers(std::move(peers));
  }

  settings_result_e
  set_custom_peers(std::vector<std::string> peers) {
    auto saved_peers = peers;
    return set_peer_configuration(std::move(saved_peers), std::move(peers));
  }

  settings_result_e
  set_peer_configuration(std::vector<std::string> saved_peers, std::vector<std::string> bound_peers) {
    std::lock_guard pairing_lock(pairing_mutex);
    auto candidate = load_settings(false, pending_defaults ? &*pending_defaults : nullptr);
    if (!candidate) return settings_result_e::invalid;
    std::map<std::string, std::string> names;
    for (const auto &peer : saved_peers) {
      const auto normalized = normalize_peer_url(peer);
      if (normalized) {
        if (const auto existing = candidate->peer_names.find(*normalized); existing != candidate->peer_names.end()) {
          names.emplace(*existing);
        }
      }
    }
    return set_peer_configuration(std::move(saved_peers), std::move(names), std::move(bound_peers));
  }

  settings_result_e
  set_peer_configuration(
    std::vector<std::string> saved_peers, std::map<std::string, std::string> peer_names,
    std::vector<std::string> bound_peers, const std::optional<peer_configuration_t> &expected, bool confirm_stop) {
    std::lock_guard pairing_lock(pairing_mutex);
    if (!accepting_settings) return settings_result_e::unavailable;
    if (saved_peers.size() > max_saved_peers || bound_peers.size() > 3) return settings_result_e::invalid;
    for (auto &peer : saved_peers) {
      const auto normalized = normalize_peer_url(peer);
      if (!normalized) return settings_result_e::invalid;
      peer = *normalized;
    }
    const std::set<std::string> unique_saved_peers(saved_peers.begin(), saved_peers.end());
    if (unique_saved_peers.size() != saved_peers.size()) return settings_result_e::invalid;
    std::map<std::string, std::string> normalized_names;
    std::set<std::string> unique_names;
    for (auto &[peer, name] : peer_names) {
      const auto normalized_peer = normalize_peer_url(peer);
      if (!normalized_peer || !unique_saved_peers.contains(*normalized_peer)) return settings_result_e::invalid;
      const auto first = std::find_if_not(name.begin(), name.end(), [](unsigned char ch) { return std::isspace(ch); });
      const auto last = std::find_if_not(name.rbegin(), name.rend(), [](unsigned char ch) { return std::isspace(ch); }).base();
      name = first < last ? std::string(first, last) : std::string {};
      if (!valid_peer_name(name)) return settings_result_e::invalid;
      if (!name.empty() && !unique_names.insert(peer_name_key(name)).second) return settings_result_e::invalid;
      if (!name.empty() && !normalized_names.emplace(*normalized_peer, std::move(name)).second) return settings_result_e::invalid;
    }
    for (auto &peer : bound_peers) {
      const auto normalized = normalize_peer_url(peer);
      if (!normalized) return settings_result_e::invalid;
      peer = *normalized;
      if (!unique_saved_peers.contains(peer)) return settings_result_e::invalid;
    }
    const std::set<std::string> unique_bound_peers(bound_peers.begin(), bound_peers.end());
    if (unique_bound_peers.size() != bound_peers.size()) return settings_result_e::invalid;

    auto candidate = load_settings(false, pending_defaults ? &*pending_defaults : nullptr);
    if (!candidate) return settings_result_e::invalid;
    // Compare and write under the same pairing lock, including changes made
    // since the editor's last poll.
    if (expected && (expected->saved_peers != candidate->saved_peers || expected->peer_names != candidate->peer_names ||
                     expected->bound_peers != discovery_peers(candidate->custom_peer, candidate->custom_backup_peers))) {
      return settings_result_e::peer_conflict;
    }
    const std::string primary = bound_peers.empty() ? std::string {} : bound_peers.front();
    const std::vector<std::string> backups(bound_peers.begin() + (bound_peers.empty() ? 0 : 1), bound_peers.end());
    auto &accepted = retry_settings ? *retry_settings : disk_settings;
    const bool catalogue_changed = candidate->saved_peers != saved_peers || candidate->peer_names != normalized_names;
    const bool bindings_changed = candidate->custom_peer != primary || candidate->custom_backup_peers != backups;
    const bool bindings_accepted = accepted.custom_peer == primary && accepted.custom_backup_peers == backups;
    // A direct binding request can explicitly apply an edit already on disk.
    // An editor that kept its original bindings only changed the catalogue.
    const bool apply_bindings = bindings_changed || (!expected && !catalogue_changed && !bindings_accepted);
    if (apply_bindings && primary.empty()) {
      // A forced switch and a forced peer together would immediately undo the stop.
      const auto effective = with_startup_overrides(settings_t {});
      if (effective.easytier_enabled && !effective.custom_peer.empty()) {
        return settings_result_e::startup_override;
      }
      if (expected && !confirm_stop && target_settings_locked().easytier_enabled) {
        return settings_result_e::stop_confirmation_required;
      }
    }

    // Keep an unbound legacy host off, but count a temporary startup peer
    // when deciding whether the host already has a binding.
    const bool disable = apply_bindings && (primary.empty() || with_startup_overrides(accepted).custom_peer.empty());
    if (catalogue_changed || bindings_changed || (disable && candidate->easytier_enabled)) {
      candidate->saved_peers = std::move(saved_peers);
      candidate->peer_names = std::move(normalized_names);
      if (disable) candidate->easytier_enabled = false;
      if (bindings_changed) candidate->peer = primary;  // Primary for single-peer hosts on rollback.
      candidate->custom_peer = primary;
      candidate->custom_backup_peers = backups;
      if (!save_settings(*candidate)) return settings_result_e::invalid;
    }

    // Keep unrelated file edits on disk until explicit apply. A name change
    // must also leave any pending runtime retry and its backoff alone.
    if (!apply_bindings) {
      if (bindings_accepted) {
        accepted.saved_peers = std::move(candidate->saved_peers);
        accepted.peer_names = std::move(candidate->peer_names);
      }
      publish_status_locked();
      return retry_settings ? settings_result_e::retry_pending : settings_result_e::applied;
    }

    auto next = accepted;
    next.saved_peers = std::move(candidate->saved_peers);
    next.peer_names = std::move(candidate->peer_names);
    next.custom_peer = std::move(candidate->custom_peer);
    next.custom_backup_peers = std::move(candidate->custom_backup_peers);
    if (disable) next.easytier_enabled = false;
    return apply_accepted_settings(next);
  }

  settings_result_e
  set_device_enabled(std::string_view uuid, bool enabled) {
    std::lock_guard pairing_lock(pairing_mutex);
    if (!accepting_settings || (retry_settings && retry_settings->reset_pending)) return settings_result_e::unavailable;
    // Recovery may remove another device's pause flag from the settings file.
    if (!ensure_devices_adopted()) return settings_result_e::invalid;
    auto candidate = load_settings(false, pending_defaults ? &*pending_defaults : nullptr);
    if (!candidate || !can_save_switch(*candidate)) return settings_result_e::invalid;
    if (candidate->reset_pending || !authorizer->device(std::string(uuid))) return settings_result_e::invalid;
    const auto update_permission = [&](settings_t &snapshot) {
      auto &disabled = snapshot.disabled_clients;
      if (enabled) return std::erase(disabled, uuid) != 0;
      if (std::find(disabled.begin(), disabled.end(), uuid) != disabled.end()) return false;
      disabled.emplace_back(uuid);
      return true;
    };
    // A device switch accepts just that UUID, even when the disk already
    // contains the requested value or a runtime restart is pending.
    auto next = retry_settings.value_or(disk_settings);
    const bool changed = update_permission(next);
    if (update_permission(*candidate) && !save_settings(*candidate)) return settings_result_e::invalid;
    const auto result = apply_accepted_settings(next);
    if (changed && (result == settings_result_e::applied || result == settings_result_e::retry_pending)) {
      metrics::record({ enabled ? metrics::action_e::device_resumed : metrics::action_e::device_paused });
    }
    return result;
  }

  settings_result_e
  reset_network() {
    std::lock_guard pairing_lock(pairing_mutex);
    if (!accepting_settings) return settings_result_e::unavailable;
    if (network_identity_overridden()) return settings_result_e::invalid;
    try {
      auto candidate = load_settings(false, pending_defaults ? &*pending_defaults : nullptr);
      if (!candidate) return settings_result_e::invalid;
      if (!candidate->reset_pending) {
        candidate->virtual_ip = random_virtual_ip(candidate->virtual_ip);
        candidate->network_name = random_network_name();
        candidate->network_secret = random_hex(32);
        candidate->disabled_clients.clear();
        candidate->reset_pending = true;
        if (!ensure_devices_adopted()) return settings_result_e::invalid;
        if (!save_settings(*candidate) && load_settings(false) != candidate) return settings_result_e::invalid;
        pending_defaults.reset();
      }
      return apply_accepted_settings(*candidate, start_reason_e::required_restart);
    }
    catch (const std::exception &error) {
      BOOST_LOG(warning) << "Unable to reset the remote connection: " << error.what();
      return settings_result_e::invalid;
    }
  }

  namespace {
    void
    set_catalogue(status_t &result, const settings_t &catalogue) {
      result.custom_peer = catalogue.custom_peer;
      result.saved_peers = catalogue.saved_peers;
      result.peer_names = catalogue.peer_names;
      result.custom_peers = discovery_peers(catalogue.custom_peer, catalogue.custom_backup_peers);
    }

    // Publish only public fields. A poll during a transaction must not enter
    // the authorizer, touch process handles, or report a confirmed outcome.
    void
    publish_status_locked() {
      const auto target = target_settings_locked();
      auto result = std::make_shared<status_t>();
      result->enabled = target.easytier_enabled;
      result->runtime_available = runtime.available();
      result->peer_overridden = has_startup_override("remote_connect_peer") || has_startup_override("remote_connect_custom_peer");
      result->enabled_overridden = has_startup_override("remote_connect_enabled");
      set_catalogue(*result, retry_settings ? *retry_settings : disk_settings);
      const auto add_device = [&](const std::string &id) {
        const auto &disabled = target.disabled_clients;
        result->devices.push_back({ id, std::find(disabled.begin(), disabled.end(), id) == disabled.end() });
      };
      if (devices_adopted && authorizer->ready()) {
        result->grants_known = true;
        for (const auto &device : authorizer->devices()) {
          add_device(device.id);
        }
      }
      else if (accepting_settings) {
        // A paused host may never have adopted the stored grants. Listing
        // them must not trigger a credential refresh or process shutdown.
        const auto stored = device_record_store::load(device_record_path());
        if (stored.status == device_record_store::load_status_e::loaded) {
          result->grants_known = stored.record.phase == credential_transaction::phase_t::stable;
          for (const auto &[id, device] : stored.record.active) {
            add_device(id);
          }
        }
      }
      const auto previous = published_status.load();
      const auto devices = [](const auto &state) { return std::min<std::size_t>(4, state.devices.size()); };
      if (accepting_settings && (!previous || previous->enabled != result->enabled ||
                                previous->custom_peers.size() != result->custom_peers.size() || devices(*previous) != devices(*result))) {
        metrics::record({ .action = metrics::action_e::config, .enabled = result->enabled,
                          .nodes = result->custom_peers.size(), .devices = devices(*result) });
      }
      published_status.store(std::move(result));
    }
  }  // namespace

  std::optional<connector_status::target_t>
  active_connector_target() {
    std::unique_lock lock(pairing_mutex, std::try_to_lock);
    if (!lock || !accepting_settings || !settings || !settings->easytier_enabled ||
        retry_settings || restore_pending || stop_pending || settings->custom_peer.empty()) {
      return std::nullopt;
    }
    const auto port = runtime.rpc_port();
    if (!port) {
      return std::nullopt;
    }
    // The editor may be showing a different, unapplied catalogue on disk.
    return connector_status::target_t {port, discovery_peers(settings->custom_peer, settings->custom_backup_peers), runtime.process_id(), core_generation};
  }

  status_t
  status() {
    std::unique_lock lock(pairing_mutex, std::try_to_lock);
    const auto snapshot = published_status.load();
    status_t result;
    if (snapshot) {
      result = *snapshot;
    } else {
      result.enabled = enabled();
    }
    if (!lock) {
      result.grants_known = false;
      result.apply_pending = true;
      result.runtime_state_known = false;
    } else {
      result.apply_pending = retry_settings.has_value() || restore_pending || stop_pending;
      result.runtime_available = runtime.available();
      std::string state_error;
      const auto state = runtime.process_state(state_error);
      result.running = state == easytier::process_state_e::running;
      result.runtime_state_known = state != easytier::process_state_e::unknown;
      // A failed reload followed by an unconfirmed stop invalidates matching
      // immediately, but the panel still needs the public ID to retry withdrawal.
      if (active_invite && (invite_deadline == steady_clock::time_point::min() ||
          (result.running && steady_clock::now() < invite_deadline && std::time(nullptr) < active_invite->expiry_unix))) {
        result.active_invite_id = active_invite->public_key_hex;
      }
      // Include external catalogue edits for the editor's optimistic check.
      if (accepting_settings) {
        if (const auto saved = load_settings(false)) {
          set_catalogue(result, *saved);
        }
      }
      lock.unlock();
    }
    result.credentials_configured = confighttp::credentials_exist();
    return result;
  }

  void
  retry_failed_settings(std::stop_token stop) {
    std::unique_lock lock(pairing_mutex);
    auto delay = 1s;
    while (!stop.stop_requested() && retry_changed.wait(lock, stop, [] { return retry_settings.has_value(); })) {
      const auto generation = retry_generation;
      if (retry_changed.wait_for(lock, stop, delay, [&] { return retry_generation != generation; })) {
        delay = 1s;
        continue;
      }
      if (stop.stop_requested()) {
        break;
      }
      // An unpair can remove a device from the pending settings during backoff.
      const auto candidate = *retry_settings;
      if (apply_settings(candidate, start_reason_e::required_restart) == settings_result_e::retry_pending) {
        delay = std::min(delay * 2, 30s);
      } else {
        clear_retry_settings();
        delay = 1s;
      }
      publish_status_locked();
    }
  }

  void
  check_runtime(steady_clock::time_point (*clock)()) {
    // A foreground change owns the runtime. The supervisor can check again
    // on its next tick instead of queuing behind a slow process operation.
    std::unique_lock pairing_lock(pairing_mutex, std::try_to_lock);
    if (!pairing_lock) {
      return;
    }
    const auto now = clock();
    // Expire unattended approvals even when no panel is polling the client list.
    lan_enrollment.expire(now);
    refresh_approval_notice_locked();
    // An already open undo dialog only needs the request ID and invitation ID.
    for (auto it = approved_enrollments.begin(); it != approved_enrollments.end();) {
      auto &receipt = it->second;
      if (now >= receipt.visible_until && receipt.undone) {
        it = approved_enrollments.erase(it);
        continue;
      }
      if (now >= receipt.visible_until && !receipt.source.address.empty()) receipt.source.address.clear();
      ++it;
    }
    if (active_invite && (now >= invite_deadline || std::time(nullptr) >= active_invite->expiry_unix)) {
      const bool expired = !invite_used && invite_deadline != steady_clock::time_point::min();
      if (withdraw_invite_locked() && expired) metrics::record({ metrics::action_e::invite_expired, metrics::method_e::invite });
    }
    if (retry_settings) {
      return;
    }
    if (stop_pending) {
      // Nothing may start until the previous core is confirmed gone, so this
      // does not depend on the enabled switch.
      if (retry_at && now < *retry_at) {
        return;
      }
      retry_at.reset();
      if (stop_locked()) {
        retry_delay = first_retry_delay;
        return;
      }
      retry_at = now + retry_delay;
      BOOST_LOG(warning) << "Retrying EasyTier shutdown in " << retry_delay.count() << " seconds";
      retry_delay = std::min(retry_delay * 2, 60s);
      return;
    }
    if (!enabled() || (!running_host_key && !restore_pending)) {
      return;
    }
    std::string error;
    const auto state = runtime.process_state(error);
    if (state == easytier::process_state_e::running && !restore_pending) {
      if (!healthy_since) {
        healthy_since = now;
      }
      if (now - *healthy_since >= 60s) {
        retry_delay = first_retry_delay;
      }
      return;
    }
    healthy_since.reset();
    // A failed query does not establish that the current core has exited.
    if (state == easytier::process_state_e::unknown) {
      return;
    }
    note_exit_locked(state);
    if (!retry_at) {
      schedule_recovery_locked(now);
      return;
    }
    if (now < *retry_at) {
      return;
    }

    // Read current pairings on each attempt and confirm the previous job has
    // exited before starting another core.
    if (restart_with_current_pairings(start_reason_e::recovery)) {
      publish_status_locked();
      BOOST_LOG(info) << "EasyTier restart launched";
      return;
    }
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
    return enrollment_enabled.load();
  }

}  // namespace remote_connect
