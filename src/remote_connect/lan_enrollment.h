#pragma once

#include "types.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <boost/function.hpp>

namespace remote_connect {
  using lan_bytes_t = std::array<std::uint8_t, 32>;

  // This identity must be constructed from the authenticated TLS request,
  // never from a request body or a forwarded HTTP header.
  struct lan_client_identity_t {
    std::string uuid;
    lan_bytes_t certificate_sha256 {};
    connection_source_t source {};
  };

  class lan_enrollment_t;

  // Only a successful, consumed challenge can produce this value. Transport
  // authentication and the current pairing state must still be checked by the
  // caller under the same lock as authorization and unpair/disable.
  class proven_lan_device_t {
  public:
    const lan_client_identity_t &identity() const { return identity_; }
    const lan_bytes_t &public_key() const { return public_key_; }

  private:
    friend class lan_enrollment_t;
    proven_lan_device_t(lan_client_identity_t identity, lan_bytes_t public_key):
        identity_(std::move(identity)), public_key_(public_key) {}
    lan_client_identity_t identity_;
    lan_bytes_t public_key_;
  };

  struct lan_challenge_t {
    lan_bytes_t challenge {};
    lan_bytes_t host_ephemeral_public_key {};
  };

  struct lan_approval_t {
    lan_client_identity_t identity;
    lan_bytes_t public_key;
    lan_bytes_t request_id;
    bool approved = false;
  };

  // Strict lowercase hex makes alternate encodings and ambiguous request
  // identities impossible. A caller must reject nullopt, not replace it.
  std::optional<lan_bytes_t> parse_lan_hex(std::string_view input);
  std::string format_lan_hex(const lan_bytes_t &input);
  // Stable mapping into 2..254. Callers must reject collisions before use.
  std::uint8_t lan_client_octet(const lan_bytes_t &certificate_sha256);

  class lan_enrollment_t {
  public:
    using clock_t = std::chrono::steady_clock;
  using clock_source_t = boost::function<clock_t::time_point()>;
    lan_enrollment_t();
    explicit lan_enrollment_t(clock_source_t clock_source);
    ~lan_enrollment_t();
    lan_enrollment_t(const lan_enrollment_t &) = delete;
    lan_enrollment_t &operator=(const lan_enrollment_t &) = delete;
    std::optional<lan_challenge_t> issue(const lan_client_identity_t &identity);
    std::optional<proven_lan_device_t> complete(const lan_client_identity_t &identity,
                                                const lan_bytes_t &challenge,
                                                const lan_bytes_t &client_public_key,
                                                const lan_bytes_t &proof);

    // One expiring request per pairing, bound to a device key with a verified proof.
    std::optional<lan_approval_t>
    request_approval(const proven_lan_device_t &device, const lan_bytes_t &request_id);
    std::optional<lan_approval_t>
    pending_approval(std::string_view uuid, bool include_approved = false);
    bool
    approve(std::string_view uuid, const lan_bytes_t &request_id);
    void
    clear_invite_approvals(std::string_view invite_id);
    void
    clear_approvals(std::optional<std::string_view> uuid = std::nullopt);
    void
    expire(clock_t::time_point now);

  private:
    struct approval_entry_t {
      lan_approval_t request;
      clock_t::time_point expires_at;
    };
    struct pending_t;
    void prune_locked(clock_t::time_point now);
    std::mutex mutex_;
    clock_source_t now_;
    std::map<lan_bytes_t, std::unique_ptr<pending_t>> pending_;
    std::map<std::string, approval_entry_t, std::less<>> approvals_;
  };
}  // namespace remote_connect
