/**
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (c) 2026 Foundation Sunshine contributors
 *
 * @file tests/unit/test_dns_txt.cpp
 * @brief Unit tests for DNS TXT query construction and parsing.
 */
#include "src/dns_txt/dns_txt.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

namespace {
  void
  append_u16(std::vector<std::uint8_t> &packet, std::uint16_t value) {
    packet.push_back(static_cast<std::uint8_t>(value >> 8));
    packet.push_back(static_cast<std::uint8_t>(value));
  }

  void
  append_name(std::vector<std::uint8_t> &packet, std::string_view name) {
    std::size_t start = 0;
    while (start < name.size()) {
      const auto dot = name.find('.', start);
      const auto end = dot == std::string_view::npos ? name.size() : dot;
      const auto label = name.substr(start, end - start);
      packet.push_back(static_cast<std::uint8_t>(label.size()));
      packet.insert(packet.end(), label.begin(), label.end());
      start = end + 1;
    }
    packet.push_back(0);
  }

  std::vector<std::uint8_t>
  txt_response(std::uint16_t id, std::string_view owner_name, const std::vector<std::string> &parts,
               bool authenticated_data = false) {
    std::vector<std::uint8_t> packet { static_cast<std::uint8_t>(id >> 8), static_cast<std::uint8_t>(id),
      0x81, static_cast<std::uint8_t>(authenticated_data ? 0xa0 : 0x80), 0, 1, 0, 1, 0, 0, 0, 0 };
    append_name(packet, owner_name);
    append_u16(packet, 16);
    append_u16(packet, 1);
    packet.insert(packet.end(), { 0xc0, 0x0c });
    append_u16(packet, 16);
    append_u16(packet, 1);
    packet.insert(packet.end(), { 0, 0, 0, 60 });
    std::size_t data_size = 0;
    for (const auto &part : parts) {
      if (part.size() > 255u) return {};
      data_size += part.size() + 1;
    }
    append_u16(packet, static_cast<std::uint16_t>(data_size));
    for (const auto &part : parts) {
      packet.push_back(static_cast<std::uint8_t>(part.size()));
      packet.insert(packet.end(), part.begin(), part.end());
    }
    return packet;
  }
}  // namespace

TEST(DnsTxt, ExposesConfiguredProviders) {
  const auto providers = alkaidlab::dns::providers();
  ASSERT_EQ(providers.size(), 4u);
  EXPECT_EQ(providers[0].name, "dnspod");
  EXPECT_EQ(providers[0].authority, "doh.pub");
  EXPECT_EQ(providers[1].name, "alidns");
  EXPECT_EQ(providers[2].name, "google");
  EXPECT_EQ(providers[3].name, "cloudflare");
}

TEST(DnsTxt, BuildsAndParsesTxtQueriesWithSplitCharacterStrings) {
  constexpr std::uint16_t query_id = 0x1234;
  const auto query = alkaidlab::dns::make_query("_lines.example.com.", query_id);
  ASSERT_TRUE(query);
  ASSERT_GE(query->size(), 12u);
  EXPECT_EQ((*query)[0], 0x12);
  EXPECT_EQ((*query)[1], 0x34);
  EXPECT_EQ((*query)[3] & 0x20, 0x00);
  EXPECT_EQ((*query)[query->size() - 4], 0);
  EXPECT_EQ((*query)[query->size() - 3], 16);

  const auto response = txt_response(query_id, "_lines.example.com", {
    "v1|line-001:udp://one.example:",
    "11010",
  });
  const auto parsed = alkaidlab::dns::parse_response(response, "_lines.example.com", query_id);
  ASSERT_TRUE(parsed);
  EXPECT_EQ(parsed->records, (std::vector<std::string> { "v1|line-001:udp://one.example:11010" }));
  EXPECT_FALSE(parsed->authenticated_data);
}

TEST(DnsTxt, RequestsAndReportsAuthenticatedDnsData) {
  constexpr std::uint16_t query_id = 0x1234;
  const auto query = alkaidlab::dns::make_query("_lines.example.com", query_id, true);
  ASSERT_TRUE(query);
  EXPECT_EQ((*query)[3] & 0x20, 0x20);

  const auto response = txt_response(query_id, "_lines.example.com", { "expected-value" }, true);
  const auto parsed = alkaidlab::dns::parse_response(response, "_lines.example.com", query_id);
  ASSERT_TRUE(parsed);
  EXPECT_TRUE(parsed->authenticated_data);
  EXPECT_EQ(parsed->records, (std::vector<std::string> { "expected-value" }));
}

TEST(DnsTxt, ConcatenatesCharacterStringsWithoutANullTerminator) {
  constexpr std::uint16_t query_id = 0x1234;
  const std::string first(255, 'a');
  const auto response = txt_response(query_id, "_lines.example.com", { first, "", "b" });
  ASSERT_NE(response.back(), 0);

  const auto parsed = alkaidlab::dns::parse_response(response, "_lines.example.com", query_id);
  ASSERT_TRUE(parsed);
  EXPECT_EQ(parsed->records, (std::vector<std::string> { first + "b" }));
}

TEST(DnsTxt, RejectsMalformedCharacterStringsAndMismatchedResponses) {
  constexpr std::uint16_t query_id = 0x1234;
  const std::string value = "v1|line-001:udp://one.example:11010";
  auto response = txt_response(query_id, "_lines.example.com", { value });

  auto invalid_length = response;
  invalid_length[invalid_length.size() - value.size() - 1] = 0xff;
  EXPECT_FALSE(alkaidlab::dns::parse_response(invalid_length, "_lines.example.com", query_id));
  EXPECT_FALSE(alkaidlab::dns::parse_response(response, "_lines.example.com", 0x4321));
  response.pop_back();
  EXPECT_FALSE(alkaidlab::dns::parse_response(response, "_lines.example.com", query_id));
}
