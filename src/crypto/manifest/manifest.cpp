/**
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (c) 2026 Foundation Sunshine contributors
 *
 * @file src/crypto/manifest/manifest.cpp
 * @brief Ed25519 verification for signed manifest records.
 */
#include "src/crypto/manifest/manifest.h"

#include <cstdint>
#include <memory>
#include <vector>

#include <openssl/evp.h>

namespace alkaidlab::crypto::manifest {
  namespace {
    std::optional<std::vector<unsigned char>>
    decode_hex(std::string_view value) {
      if (value.size() != 64) {
        return std::nullopt;
      }
      std::vector<unsigned char> bytes;
      bytes.reserve(value.size() / 2);
      const auto digit = [](char ch) -> int {
        if (ch >= '0' && ch <= '9') {
          return ch - '0';
        }
        if (ch >= 'a' && ch <= 'f') {
          return ch - 'a' + 10;
        }
        if (ch >= 'A' && ch <= 'F') {
          return ch - 'A' + 10;
        }
        return -1;
      };
      for (std::size_t index = 0; index < value.size(); index += 2) {
        const auto high = digit(value[index]);
        const auto low = digit(value[index + 1]);
        if (high < 0 || low < 0) {
          return std::nullopt;
        }
        bytes.push_back(static_cast<unsigned char>((high << 4) | low));
      }
      return bytes;
    }

    // A 64-byte signature is 86 base64url characters. The last character
    // carries four padding bits, which must be zero.
    std::optional<std::vector<unsigned char>>
    decode_signature(std::string_view value) {
      if (value.size() != 86) {
        return std::nullopt;
      }
      std::vector<unsigned char> bytes;
      bytes.reserve(64);
      std::uint32_t accumulator = 0;
      unsigned available_bits = 0;
      for (const auto ch : value) {
        unsigned digit = 0;
        if (ch >= 'A' && ch <= 'Z') {
          digit = static_cast<unsigned>(ch - 'A');
        } else if (ch >= 'a' && ch <= 'z') {
          digit = static_cast<unsigned>(ch - 'a' + 26);
        } else if (ch >= '0' && ch <= '9') {
          digit = static_cast<unsigned>(ch - '0' + 52);
        } else if (ch == '-') {
          digit = 62;
        } else if (ch == '_') {
          digit = 63;
        } else {
          return std::nullopt;
        }

        accumulator = (accumulator << 6) | digit;
        available_bits += 6;
        if (available_bits >= 8) {
          available_bits -= 8;
          bytes.push_back(static_cast<unsigned char>((accumulator >> available_bits) & 0xff));
        }
      }
      if (bytes.size() != 64 || available_bits != 4 || (accumulator & 0x0f) != 0) {
        return std::nullopt;
      }
      return bytes;
    }
  }  // namespace

  bool
  verify_ed25519(std::string_view payload, std::string_view signature_base64url, std::string_view public_key_hex) {
    const auto public_key = decode_hex(public_key_hex);
    const auto signature = decode_signature(signature_base64url);
    if (!public_key || !signature) {
      return false;
    }

    using key_ptr = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
    using context_ptr = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
    key_ptr key(EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, public_key->data(), public_key->size()), EVP_PKEY_free);
    context_ptr context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!key || !context || EVP_DigestVerifyInit(context.get(), nullptr, nullptr, nullptr, key.get()) != 1) {
      return false;
    }
    return EVP_DigestVerify(context.get(), signature->data(), signature->size(),
                            reinterpret_cast<const unsigned char *>(payload.data()), payload.size()) == 1;
  }

  std::optional<verified_record_t>
  verify_record(std::string_view record, std::string_view expected_key_id, std::string_view public_key_hex) {
    constexpr std::string_view signature_marker = "|sig=";
    constexpr std::string_view key_marker = "|kid=";
    // Each marker must appear exactly once, at the end of its part.
    const auto signature_start = record.rfind(signature_marker);
    if (signature_start == std::string_view::npos || signature_start + signature_marker.size() == record.size() ||
        record.find(signature_marker) != signature_start) {
      return std::nullopt;
    }
    const auto signed_payload = record.substr(0, signature_start);
    const auto key_start = signed_payload.rfind(key_marker);
    if (key_start == std::string_view::npos || key_start + key_marker.size() == signed_payload.size() ||
        signed_payload.find(key_marker) != key_start) {
      return std::nullopt;
    }
    const auto key_id = signed_payload.substr(key_start + key_marker.size());
    if (key_id != expected_key_id ||
        !verify_ed25519(signed_payload, record.substr(signature_start + signature_marker.size()), public_key_hex)) {
      return std::nullopt;
    }
    return verified_record_t { signed_payload, key_id };
  }
}  // namespace alkaidlab::crypto::manifest
