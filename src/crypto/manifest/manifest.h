/**
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (c) 2026 Foundation Sunshine contributors
 *
 * @file src/crypto/manifest/manifest.h
 * @brief Ed25519 verification for signed manifest records.
 */
#pragma once

#include <optional>
#include <string_view>

namespace alkaidlab::crypto::manifest {
  // Views into the verified record. The caller keeps the record alive.
  struct verified_record_t {
    std::string_view payload;
    std::string_view key_id;
  };

  // The signature is 64 bytes in base64url, the public key 32 bytes in hex.
  bool
  verify_ed25519(std::string_view payload, std::string_view signature_base64url,
                 std::string_view public_key_hex);

  // A record is "<payload>|kid=<key id>|sig=<signature>". The signature covers
  // the payload together with its key id, and the key id must equal the
  // expected one, so a record signed for one key is not accepted as another.
  std::optional<verified_record_t>
  verify_record(std::string_view record, std::string_view expected_key_id, std::string_view public_key_hex);
}  // namespace alkaidlab::crypto::manifest
