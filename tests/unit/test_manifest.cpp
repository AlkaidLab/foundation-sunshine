/**
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (c) 2026 Foundation Sunshine contributors
 *
 * @file tests/unit/test_manifest.cpp
 * @brief Unit tests for signed manifest record verification.
 */
#include "src/crypto/manifest/manifest.h"

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>
#include <openssl/evp.h>

namespace {
  // RFC 8032 test vector 1.
  constexpr std::string_view test_public_key = "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a";
  constexpr std::string_view private_seed = "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60";

  std::vector<unsigned char>
  decode_hex(std::string_view value) {
    std::vector<unsigned char> bytes;
    for (std::size_t index = 0; index < value.size(); index += 2) {
      bytes.push_back(static_cast<unsigned char>(std::stoi(std::string(value.substr(index, 2)), nullptr, 16)));
    }
    return bytes;
  }

  std::string
  encode_base64url(std::span<const unsigned char> bytes) {
    static constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string encoded;
    std::uint32_t accumulator = 0;
    unsigned available_bits = 0;
    for (const auto byte : bytes) {
      accumulator = (accumulator << 8) | byte;
      available_bits += 8;
      while (available_bits >= 6) {
        available_bits -= 6;
        encoded.push_back(alphabet[(accumulator >> available_bits) & 0x3f]);
      }
    }
    if (available_bits != 0) {
      encoded.push_back(alphabet[(accumulator << (6 - available_bits)) & 0x3f]);
    }
    return encoded;
  }

  std::string
  signed_record(std::string_view payload) {
    const auto seed = decode_hex(private_seed);
    using key_ptr = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
    using context_ptr = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
    key_ptr key(EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, seed.data(), seed.size()), EVP_PKEY_free);
    context_ptr context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    std::array<unsigned char, 64> signature {};
    std::size_t signature_size = signature.size();
    if (!key || !context || EVP_DigestSignInit(context.get(), nullptr, nullptr, nullptr, key.get()) != 1 ||
        EVP_DigestSign(context.get(), signature.data(), &signature_size,
                       reinterpret_cast<const unsigned char *>(payload.data()), payload.size()) != 1) {
      return {};
    }
    return std::string(payload) + "|sig=" + encode_base64url(signature);
  }
}  // namespace

TEST(CryptoManifest, RejectsTamperingAndUnknownKeyIds) {
  constexpr std::string_view payload = "v2|epoch=1|rev=1|line-001:udp://peer.example:11010|kid=test-1";
  const auto record = signed_record(payload);
  const auto verified = alkaidlab::crypto::manifest::verify_record(record, "test-1", test_public_key);
  ASSERT_TRUE(verified);
  EXPECT_EQ(verified->payload, payload);
  EXPECT_FALSE(alkaidlab::crypto::manifest::verify_record(record, "other-key", test_public_key));

  auto changed = record;
  const auto address = changed.find("peer.example");
  ASSERT_NE(address, std::string::npos);
  changed.replace(address, std::string_view("peer.example").size(), "evil.example");
  EXPECT_FALSE(alkaidlab::crypto::manifest::verify_record(changed, "test-1", test_public_key));
}
