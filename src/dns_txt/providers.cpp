/**
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (c) 2026 Foundation Sunshine contributors
 *
 * @file src/dns_txt/providers.cpp
 * @brief Built-in DNS-over-HTTPS provider definitions.
 */
#include "src/dns_txt/dns_txt.h"

#include <array>

namespace alkaidlab::dns {
  namespace {
    constexpr std::array<provider_t, 4> resolver_providers { {
      { provider_e::dnspod, "dnspod", "doh.pub", "/dns-query" },
      { provider_e::alidns, "alidns", "dns.alidns.com", "/dns-query" },
      { provider_e::google, "google", "dns.google", "/dns-query" },
      { provider_e::cloudflare, "cloudflare", "cloudflare-dns.com", "/dns-query" },
    } };
  }

  std::span<const provider_t>
  providers() {
    return resolver_providers;
  }
}  // namespace alkaidlab::dns
