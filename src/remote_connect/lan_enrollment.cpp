#include "lan_enrollment.h"
#include "observations.h"

#include <algorithm>
#include <memory>
#include <vector>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

namespace remote_connect {
  namespace {
    constexpr auto challenge_lifetime = std::chrono::seconds(30);
    constexpr std::size_t max_pending = 32;
    constexpr auto approval_lifetime = std::chrono::minutes(3);
    constexpr char proof_label[] = "SUNSHINE-VPLUS-LAN-ENROLL-V1";
    using key_t = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
    using context_t = std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)>;

    bool all_zero(const lan_bytes_t &value) {
      return std::all_of(value.begin(), value.end(), [](std::uint8_t byte) { return byte == 0; });
    }

    bool valid_identity(const lan_client_identity_t &identity) {
      return !identity.uuid.empty() && identity.uuid.size() <= 64 && !all_zero(identity.certificate_sha256) &&
             std::all_of(identity.uuid.begin(), identity.uuid.end(), [](unsigned char c) {
               return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '-' || c == '_';
             });
    }

    bool same_identity(const lan_client_identity_t &a, const lan_client_identity_t &b) {
      return a.uuid == b.uuid &&
             CRYPTO_memcmp(a.certificate_sha256.data(), b.certificate_sha256.data(), a.certificate_sha256.size()) == 0;
    }

    struct secret_t {
      lan_bytes_t bytes {};
      ~secret_t() { OPENSSL_cleanse(bytes.data(), bytes.size()); }
    };
  }  // namespace

  struct lan_enrollment_t::pending_t {
    lan_client_identity_t identity;
    clock_t::time_point expires_at;
    secret_t private_key;
    lan_bytes_t public_key {};
  };

  lan_enrollment_t::lan_enrollment_t(): now_([] { return clock_t::now(); }) {}
  lan_enrollment_t::lan_enrollment_t(clock_source_t clock_source): now_(std::move(clock_source)) {}
  lan_enrollment_t::~lan_enrollment_t() = default;

  std::optional<lan_bytes_t> parse_lan_hex(std::string_view input) {
    if (input.size() != 64) return std::nullopt;
    lan_bytes_t out {};
    auto digit = [](char c) -> int {
      if (c >= '0' && c <= '9') return c - '0';
      if (c >= 'a' && c <= 'f') return c - 'a' + 10;
      return -1;
    };
    for (std::size_t i = 0; i < out.size(); ++i) {
      const auto high = digit(input[i * 2]);
      const auto low = digit(input[i * 2 + 1]);
      if (high < 0 || low < 0) return std::nullopt;
      out[i] = static_cast<std::uint8_t>((high << 4) | low);
    }
    return out;
  }

  std::string format_lan_hex(const lan_bytes_t &input) {
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(input.size() * 2);
    for (const auto byte : input) {
      result.push_back(digits[byte >> 4]);
      result.push_back(digits[byte & 15]);
    }
    return result;
  }

  std::uint8_t lan_client_octet(const lan_bytes_t &certificate_sha256) {
    unsigned int value = 0;
    for (const auto byte : certificate_sha256) value = (value * 256 + byte) % 253;
    return static_cast<std::uint8_t>(value + 2);
  }

  void lan_enrollment_t::expire(clock_t::time_point now) {
    std::lock_guard lock(mutex_);
    prune_locked(now);
  }

  void lan_enrollment_t::prune_locked(clock_t::time_point now) {
    for (auto it = pending_.begin(); it != pending_.end();) {
      if (it->second->expires_at <= now) it = pending_.erase(it);
      else ++it;
    }
    std::erase_if(approvals_, [&](const auto &entry) {
      if (entry.second.expires_at > now) return false;
      const auto &request = entry.second.request;
      if (!request.approved) metrics::record({ metrics::action_e::approval_timeout, enrollment_method(request.identity.source) });
      return true;
    });
  }

  std::optional<lan_approval_t>
  lan_enrollment_t::request_approval(const proven_lan_device_t &device, const lan_bytes_t &request_id) {
    std::lock_guard lock(mutex_);
    const auto now = now_();
    prune_locked(now);
    const auto existing = approvals_.find(device.identity().uuid);
    if (existing != approvals_.end()) {
      const auto &request = existing->second.request;
      if (!same_identity(request.identity, device.identity()) || request.public_key != device.public_key()) return std::nullopt;
      if (request.identity.source == device.identity().source) return request;
      // A verified device switched networks. Require a fresh confirmation on the new path.
      approvals_.erase(existing);
    }
    if (approvals_.size() >= max_pending) return std::nullopt;
    lan_approval_t request { device.identity(), device.public_key(), request_id };
    approvals_.emplace(request.identity.uuid, approval_entry_t { request, now + approval_lifetime });
    return request;
  }

  std::optional<lan_approval_t>
  lan_enrollment_t::pending_approval(std::string_view uuid, bool include_approved) {
    std::lock_guard lock(mutex_);
    prune_locked(now_());
    const auto entry = approvals_.find(uuid);
    if (entry == approvals_.end() || (!include_approved && entry->second.request.approved)) return std::nullopt;
    return entry->second.request;
  }

  bool
  lan_enrollment_t::approve(std::string_view uuid, const lan_bytes_t &request_id) {
    std::lock_guard lock(mutex_);
    prune_locked(now_());
    const auto entry = approvals_.find(uuid);
    if (entry == approvals_.end() || entry->second.request.request_id != request_id) return false;
    entry->second.request.approved = true;
    return true;
  }

  void
  lan_enrollment_t::clear_invite_approvals(std::string_view invite_id) {
    if (invite_id.empty()) return;
    std::lock_guard lock(mutex_);
    std::erase_if(approvals_, [&](const auto &entry) {
      return entry.second.request.identity.source.invite_id == invite_id;
    });
  }

  void
  lan_enrollment_t::clear_approvals(std::optional<std::string_view> uuid) {
    std::lock_guard lock(mutex_);
    if (!uuid) {
      approvals_.clear();
    }
    else if (const auto entry = approvals_.find(*uuid); entry != approvals_.end()) {
      approvals_.erase(entry);
    }
  }

  std::optional<lan_challenge_t> lan_enrollment_t::issue(const lan_client_identity_t &identity) {
    if (!valid_identity(identity)) return std::nullopt;
    std::lock_guard lock(mutex_);
    const auto now = now_();
    prune_locked(now);
    if (pending_.size() >= max_pending) return std::nullopt;
    auto pending = std::make_unique<pending_t>();
    pending->identity = identity;
    pending->expires_at = now + challenge_lifetime;
    lan_bytes_t challenge {};
    if (RAND_priv_bytes(pending->private_key.bytes.data(), static_cast<int>(pending->private_key.bytes.size())) != 1 ||
        RAND_bytes(challenge.data(), static_cast<int>(challenge.size())) != 1 || all_zero(challenge)) return std::nullopt;
    key_t key(EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, pending->private_key.bytes.data(),
                                            pending->private_key.bytes.size()), EVP_PKEY_free);
    std::size_t size = pending->public_key.size();
    if (!key || EVP_PKEY_get_raw_public_key(key.get(), pending->public_key.data(), &size) != 1 ||
        size != pending->public_key.size() || all_zero(pending->public_key)) return std::nullopt;
    lan_challenge_t result {challenge, pending->public_key};
    if (!pending_.emplace(challenge, std::move(pending)).second) return std::nullopt;
    return result;
  }

  std::optional<proven_lan_device_t> lan_enrollment_t::complete(
      const lan_client_identity_t &identity, const lan_bytes_t &challenge,
      const lan_bytes_t &client_public_key, const lan_bytes_t &proof) {
    std::unique_ptr<pending_t> pending;
    {
      std::lock_guard lock(mutex_);
      prune_locked(now_());
      const auto it = pending_.find(challenge);
      if (it == pending_.end() || !same_identity(identity, it->second->identity) ||
          identity.source != it->second->identity.source) return std::nullopt;
      pending = std::move(it->second);
      pending_.erase(it);  // A proof, including a failed proof, consumes the challenge.
    }
    if (now_() >= pending->expires_at || all_zero(client_public_key)) return std::nullopt;
    key_t host(EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, pending->private_key.bytes.data(),
                                             pending->private_key.bytes.size()), EVP_PKEY_free);
    key_t client(EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr, client_public_key.data(),
                                              client_public_key.size()), EVP_PKEY_free);
    context_t derive(host ? EVP_PKEY_CTX_new(host.get(), nullptr) : nullptr, EVP_PKEY_CTX_free);
    secret_t shared;
    std::size_t shared_size = shared.bytes.size();
    if (!host || !client || !derive || EVP_PKEY_derive_init(derive.get()) != 1 ||
        EVP_PKEY_derive_set_peer(derive.get(), client.get()) != 1 ||
        EVP_PKEY_derive(derive.get(), shared.bytes.data(), &shared_size) != 1 ||
        shared_size != shared.bytes.size() || all_zero(shared.bytes)) return std::nullopt;
    std::vector<std::uint8_t> transcript;
    transcript.insert(transcript.end(), proof_label, proof_label + sizeof(proof_label));
    transcript.insert(transcript.end(), challenge.begin(), challenge.end());
    transcript.insert(transcript.end(), pending->public_key.begin(), pending->public_key.end());
    transcript.insert(transcript.end(), client_public_key.begin(), client_public_key.end());
    secret_t expected;
    unsigned int length = 0;
    if (!HMAC(EVP_sha256(), shared.bytes.data(), static_cast<int>(shared.bytes.size()), transcript.data(),
              transcript.size(), expected.bytes.data(), &length) || length != expected.bytes.size() ||
        CRYPTO_memcmp(expected.bytes.data(), proof.data(), proof.size()) != 0 ||
        now_() >= pending->expires_at) return std::nullopt;
    return proven_lan_device_t(identity, client_public_key);
  }
}  // namespace remote_connect
