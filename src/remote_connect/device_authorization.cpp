#include "device_authorization.h"

#include <algorithm>
#include <utility>

#include "core_config.h"

namespace remote_connect {
  namespace {
    using credential_transaction::action_t;
    using credential_transaction::device_t;
    using credential_transaction::phase_t;
    using credential_transaction::record_t;

    // The in-memory record is the revision that is on disk, or is unrecovered;
    // nothing may be built on it.
    constexpr char unavailable_error[] =
      "Remote device authorization is unavailable until the stored device record is restored; restart Sunshine";
    // The stored record is sound but an operation was left open.
    constexpr char unfinished_error[] =
      "The device record holds an unfinished operation; restart Sunshine to recover it";

    authorization_result_t
    failure(std::string error) {
      return { false, std::move(error) };
    }

    bool
    valid_device_id(std::string_view id) {
      return !id.empty() && id.size() <= 64 &&
             std::all_of(id.begin(), id.end(), [](unsigned char c) {
               return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                      c == '-' || c == '_';
             });
    }
  }  // namespace

  device_authorizer_t::device_authorizer_t(device_authorization_effects_t effects):
      effects_(std::move(effects)) {}

  bool
  device_authorizer_t::start_transaction_locked() {
    if (!effects_.next_transaction_id) return false;
    const auto id = effects_.next_transaction_id();
    if (!id) return false;
    transaction_id_ = *id;
    return true;
  }

  bool
  device_authorizer_t::step_locked(action_t action, std::optional<device_t> candidate, std::string target_id) {
    credential_transaction::event_t event;
    event.action = action;
    event.expected_revision = record_.revision;
    event.transaction_id = transaction_id_;
    event.candidate = std::move(candidate);
    event.target_id = std::move(target_id);

    auto after = credential_transaction::reduce(record_, event);
    if (!after) return false;
    if (!effects_.persist || !effects_.persist(*after)) {
      usable_ = false;
      return false;
    }
    record_ = std::move(*after);
    return true;
  }

  std::vector<std::string>
  device_authorizer_t::active_keys_locked(std::string_view exclude) const {
    std::vector<std::string> keys;
    keys.reserve(record_.active.size());
    for (const auto &[id, device] : record_.active) {
      if (id == exclude) continue;
      if (!effects_.permits || effects_.permits(device)) {
        keys.push_back(core_config::key_hex(device.easytier_public_key));
      }
    }
    return keys;
  }

  std::optional<std::vector<std::string>>
  device_authorizer_t::authorized_keys() const {
    std::lock_guard lock(mutex_);
    if (!usable_ || record_.phase != phase_t::stable) return std::nullopt;
    return active_keys_locked();
  }

  bool
  device_authorizer_t::ready() const {
    std::lock_guard lock(mutex_);
    return usable_ && record_.phase == phase_t::stable;
  }

  authorization_result_t
  device_authorizer_t::apply_current(std::string_view exclude) {
    std::lock_guard lock(mutex_);
    if (!usable_ || record_.phase != phase_t::stable) return failure(unavailable_error);
    if (!apply_locked(active_keys_locked(exclude))) return failure("The runtime did not accept the current device authorization set");
    return { true, {} };
  }

  bool
  device_authorizer_t::apply_locked(const std::vector<std::string> &keys) {
    return effects_.apply && effects_.apply(keys);
  }

  authorization_result_t
  device_authorizer_t::adopt(record_t record) {
    std::lock_guard lock(mutex_);
    usable_ = false;
    transaction_id_ = {};

    if (!credential_transaction::valid(record)) {
      record_ = {};
      return failure("The stored device record is invalid; no remote device is authorized until it is repaired");
    }
    record_ = std::move(record);

    if (record_.phase != phase_t::stable) {
      // Recovery continues the transaction the crash interrupted, so it has to
      // carry the id that transaction was started with.
      transaction_id_ = record_.transaction_id;
      const bool closed = record_.phase == phase_t::recovery_closed || step_locked(action_t::recover_closed);
      if (!closed || !step_locked(action_t::finish_closed)) {
        return failure(unavailable_error);
      }
    }
    transaction_id_ = {};

    // The record is sound and stored from here on, so it stays adopted even
    // when the runtime is not aligned with it yet.
    usable_ = true;
    if (!apply_locked(active_keys_locked())) {
      // The runtime's key set is unknown now. An empty set is the one state
      // that cannot be more permissive than the record.
      const bool closed = apply_locked({});
      return failure(
        closed ? "The remote devices are recorded, but the runtime did not accept them; remote access is closed"
               : "The remote devices are recorded, but the runtime state is unknown"
      );
    }
    return { true, {} };
  }

  std::vector<device_t>
  device_authorizer_t::devices() const {
    std::lock_guard lock(mutex_);
    std::vector<device_t> out;
    out.reserve(record_.active.size());
    for (const auto &[id, device] : record_.active) {
      (void) id;
      out.push_back(device);
    }
    return out;
  }

  std::optional<device_t>
  device_authorizer_t::device(const std::string &id) const {
    std::lock_guard lock(mutex_);
    const auto found = record_.active.find(id);
    if (found == record_.active.end()) return std::nullopt;
    return found->second;
  }

  authorization_result_t
  device_authorizer_t::authorize_proven_lan(
    const proven_lan_device_t &candidate, const credential_transaction::device_t &device) {
    std::lock_guard lock(mutex_);
    if (!usable_) return failure(unavailable_error);
    if (record_.phase != phase_t::stable) return failure(unfinished_error);
    if (!device.has_key_pair() || !valid_device_id(device.id) || device.id != candidate.identity().uuid ||
        device.gamestream_certificate_sha256 != candidate.identity().certificate_sha256) {
      return failure("The enrollment credential does not match the paired client");
    }
    const auto existing = record_.active.find(device.id);
    if (existing != record_.active.end() && existing->second == device) return {true, {}};

    // Two certificates can hash to the same virtual address.
    for (const auto &[id, authorized] : record_.active) {
      if (id != device.id && lan_client_octet(authorized.gamestream_certificate_sha256) ==
                              lan_client_octet(device.gamestream_certificate_sha256)) {
        return failure("The remote virtual address conflicts with an existing device");
      }
    }
    if (!start_transaction_locked()) return failure("Unable to start an authorization transaction");
    const bool added = existing != record_.active.end()
                         ? step_locked(action_t::issue_key_pair, device)
                         : step_locked(action_t::prepare_add, device) && step_locked(action_t::add_verified) && step_locked(action_t::commit_add);
    if (!added) {
      return failure(
        usable_ ? "The device was not authorized: its id, key or certificate is already enrolled"
                : "The device record could not be stored; the device was not authorized"
      );
    }

    // The record now authorizes the device. The runtime is aligned with it
    // before the transaction is closed.
    if (!apply_locked(active_keys_locked())) {
      const bool closed = apply_locked({});
      // Leave the transaction open on purpose: the next adopt() recovers it
      // and aligns the runtime again.
      return failure(
        closed
          ? "The device is recorded, but the runtime did not accept it; remote access is closed until Sunshine restarts"
          : "The device is recorded, but the runtime state is unknown; restart Sunshine before relying on remote access"
      );
    }
    if (!step_locked(action_t::finish_closed)) return failure(unavailable_error);
    return { true, {} };
  }

  authorization_result_t
  device_authorizer_t::revoke(std::string_view device_id, const boost::function<bool()> &cleanup) {
    std::lock_guard lock(mutex_);
    if (!usable_) return failure(unavailable_error);
    if (record_.phase != phase_t::stable) return failure(unfinished_error);
    if (!valid_device_id(device_id)) {
      return failure("A device id must be 1 to 64 letters, digits, hyphens or underscores");
    }
    if (!start_transaction_locked()) return failure("Unable to start a revocation transaction");

    if (!step_locked(action_t::prepare_revoke, std::nullopt, std::string(device_id))) {
      return failure(usable_ ? "That device is not enrolled" : "The device record could not be stored; the device was not revoked");
    }

    // The record stopped authorizing the device the moment that was stored.
    if (!apply_locked(active_keys_locked())) {
      const bool closed = apply_locked({});
      return failure(
        closed
          ? "The device is revoked, but the runtime did not accept the change; remote access is closed until Sunshine restarts"
          : "The device is revoked in the record, but the runtime state is unknown; restart Sunshine to close its access"
      );
    }
    if (!step_locked(action_t::revoke_verified) || !step_locked(action_t::commit_revoke)) {
      return failure(unavailable_error);
    }
    if (cleanup && !cleanup()) {
      usable_ = false;
      return failure("Device revoked, but its preferences still require cleanup");
    }
    if (!step_locked(action_t::finish_closed)) {
      return failure(unavailable_error);
    }
    return { true, {} };
  }
}  // namespace remote_connect
