/**
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (c) 2026 Foundation Sunshine contributors
 *
 * @file tests/tools/remote_connect_dnssec_probe.cpp
 * @brief Opt-in live probe for DNS-over-HTTPS resolver behavior.
 */
#include "src/dns_txt/dns_txt.h"

#include <algorithm>
#include <chrono>
#include <future>
#include <iostream>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace {
  using alkaidlab::dns::provider_e;
  using alkaidlab::dns::provider_t;

  void
  print_usage(const char *program) {
    std::cerr << "Usage: " << program << " --domain <TXT-owner-name> --value <expected-TXT-value> [--provider <name|all>]\n"
              << "Providers: dnspod, alidns, google, cloudflare, all (default)\n";
  }

  std::optional<provider_e>
  parse_provider(std::string_view name) {
    for (const auto &provider : alkaidlab::dns::providers()) {
      if (provider.name == name) return provider.id;
    }
    return std::nullopt;
  }

  struct provider_result_t {
    std::string_view name;
    std::chrono::milliseconds::rep elapsed_ms = 0;
    bool query_succeeded = false;
    bool value_matches = false;
  };

  provider_result_t
  run_provider(std::string_view domain, std::string_view expected_value, const provider_t &provider) {
    const auto started = std::chrono::steady_clock::now();
    const auto response = alkaidlab::dns::query(domain, provider.id, true);
    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - started).count();
    const bool matches = response && response->records.front() == expected_value;
    return { provider.name, elapsed_ms, response.has_value(), matches };
  }
}  // namespace

int
main(int argc, char **argv) {
  std::string_view domain;
  std::string_view expected_value;
  std::string_view provider_name = "all";
  for (int index = 1; index < argc; ++index) {
    const std::string_view argument = argv[index];
    if (argument == "--domain" && index + 1 < argc) {
      domain = argv[++index];
    }
    else if (argument == "--value" && index + 1 < argc) {
      expected_value = argv[++index];
    }
    else if (argument == "--provider" && index + 1 < argc) {
      provider_name = argv[++index];
    }
    else {
      print_usage(argv[0]);
      return 2;
    }
  }

  if (domain.empty() || expected_value.empty()) {
    print_usage(argv[0]);
    return 2;
  }

  if (provider_name != "all") {
    const auto selected_provider = parse_provider(provider_name);
    if (!selected_provider) {
      std::cerr << "Unknown DoH provider: " << provider_name << '\n';
      print_usage(argv[0]);
      return 2;
    }
    const auto providers = alkaidlab::dns::providers();
    const auto provider = std::find_if(providers.begin(), providers.end(), [&](const auto &entry) {
      return entry.id == *selected_provider;
    });
    const auto result = run_provider(domain, expected_value, *provider);
    if (!result.query_succeeded) {
      std::cerr << "FAIL " << result.name << " after " << result.elapsed_ms
                << " ms. DNSSEC-authenticated TXT answer was unavailable\n";
      return 1;
    }
    if (!result.value_matches) {
      std::cerr << "FAIL " << result.name << " returned a different TXT value after "
                << result.elapsed_ms << " ms\n";
      return 1;
    }
    std::cout << "PASS " << result.name << " returned the expected DNSSEC-authenticated TXT value in "
              << result.elapsed_ms << " ms\n";
    return 0;
  }

  std::vector<std::future<provider_result_t>> provider_checks;
  for (const auto &provider : alkaidlab::dns::providers()) {
    provider_checks.emplace_back(std::async(std::launch::async, [domain, expected_value, provider] {
      return run_provider(domain, expected_value, provider);
    }));
  }
  auto production_check = std::async(std::launch::async, [domain] {
    const auto started = std::chrono::steady_clock::now();
    auto response = alkaidlab::dns::query(domain);
    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - started).count();
    return std::pair { std::move(response), elapsed_ms };
  });

  int failures = 0;
  for (auto &provider_check : provider_checks) {
    const auto result = provider_check.get();
    if (!result.query_succeeded) {
      std::cerr << "FAIL " << result.name << " after " << result.elapsed_ms
                << " ms. DNSSEC-authenticated TXT answer was unavailable\n";
      ++failures;
    }
    else if (!result.value_matches) {
      std::cerr << "FAIL " << result.name << " returned a different TXT value after "
                << result.elapsed_ms << " ms\n";
      ++failures;
    }
    else {
      std::cout << "PASS " << result.name << " returned the expected DNSSEC-authenticated TXT value in "
                << result.elapsed_ms << " ms\n";
    }
  }

  auto [parallel_response, parallel_elapsed_ms] = production_check.get();
  if (!parallel_response || parallel_response->size() != 1 || parallel_response->front() != expected_value) {
    std::cerr << "FAIL parallel production query did not return the expected TXT value after "
              << parallel_elapsed_ms << " ms\n";
    ++failures;
  }
  else {
    std::cout << "PASS parallel production query returned the expected TXT value in "
              << parallel_elapsed_ms << " ms\n";
  }
  return failures == 0 ? 0 : 1;
}
