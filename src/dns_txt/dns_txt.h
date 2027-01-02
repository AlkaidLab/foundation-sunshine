/**
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (c) 2026 Foundation Sunshine contributors
 *
 * @file src/dns_txt/dns_txt.h
 * @brief Public DNS TXT and DNS-over-HTTPS API.
 */
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace alkaidlab::dns {
  enum class provider_e { dnspod, alidns, google, cloudflare };

  struct provider_t {
    provider_e id;
    std::string_view name;
    std::string_view authority;
    std::string_view target;
  };

  struct response_t {
    provider_e provider = provider_e::dnspod;
    std::vector<std::string> records;
    bool authenticated_data = false;
  };

  std::span<const provider_t>
  providers();

  std::optional<std::vector<std::uint8_t>>
  make_query(std::string_view owner_name, std::uint16_t query_id, bool request_authenticated_data = false);

  // Returns parsed TXT records and the resolver's authenticated-data status.
  // A null result means the response was malformed or did not answer this query.
  std::optional<response_t>
  parse_response(std::span<const std::uint8_t> packet, std::string_view owner_name, std::uint16_t query_id);

  // Queries one provider and optionally requires its DNSSEC-authenticated-data bit.
  std::optional<response_t>
  query(std::string_view owner_name, provider_e provider, bool require_dnssec);

  // Queries TXT records through the built-in HTTPS DoH resolver chain.
  std::optional<std::vector<std::string>>
  query(std::string_view owner_name);

  // Returns every structurally valid DoH response so callers can perform
  // application-level validation before selecting a provider.
  std::vector<response_t>
  query_all(std::string_view owner_name);
}  // namespace alkaidlab::dns
