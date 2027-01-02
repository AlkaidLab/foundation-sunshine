#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>

namespace remote_connect::host_key {
  using private_key_t = std::array<std::uint8_t, 32>;
  using public_key_t = std::array<std::uint8_t, 32>;

  struct key_pair_t {
    private_key_t private_key {};
    public_key_t public_key {};
  };

  enum class load_status_e {
    // No file yet: remote access has never started on this host.
    fresh,
    // A well-formed file holding a usable key.
    loaded,
    // The file exists but is not a well-formed host key.
    invalid,
    // The file exists but could not be read.
    unreadable,
  };

  struct load_result_t {
    load_status_e status;
    // The stored private key when the status is `loaded`.
    std::optional<private_key_t> private_key;
  };

  // The X25519 public key that belongs to `private_key`, or nullopt when
  // those bytes do not make a usable key pair.
  std::optional<public_key_t>
  public_key_of(const private_key_t &private_key);

  // A fresh X25519 key pair, or nullopt when one could not be made.
  std::optional<key_pair_t>
  generate();

  // Reads the host key: the key the EasyTier core shows to devices, which
  // write its public half down and refuse a host that shows another.
  //
  // `invalid` and `unreadable` must stop remote access rather than be treated
  // as "no key yet": a replacement key would turn every paired device away.
  load_result_t
  load(const std::filesystem::path &path);

  // Stores the private key in one step, in a file closed to everyone but
  // SYSTEM, administrators and its owner on Windows. Returns false for bytes
  // that do not make a usable key pair, without writing anything.
  bool
  store(const std::filesystem::path &path, const private_key_t &private_key);
}  // namespace remote_connect::host_key
