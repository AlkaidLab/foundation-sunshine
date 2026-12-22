/**
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (c) 2026 Foundation Sunshine contributors
 *
 * @file src/dns_txt/dns_txt.cpp
 * @brief DNS message handling and DoH queries.
 */
#include "src/dns_txt/dns_txt.h"

#include "src/http/client.h"

#include <algorithm>
#include <atomic>
#include <array>
#include <cctype>
#include <cstddef>
#include <future>
#include <memory>
#include <iterator>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <boost/asio/io_context.hpp>

namespace alkaidlab::dns {
  namespace {
    constexpr std::size_t dns_header_size = 12;
    constexpr std::size_t maximum_dns_message_size = 8192;
    constexpr std::size_t maximum_txt_value_size = 4096;
    constexpr std::size_t maximum_answer_records = 64;
    constexpr long doh_connect_timeout_ms = 3000;
    constexpr long doh_request_timeout_ms = 12000;

    bool
    valid_owner_name(std::string_view name) {
      if (name.empty() || name.size() > 254) return false;
      if (name.back() == '.') name.remove_suffix(1);
      if (name.empty() || name.size() > 253) return false;
      std::size_t start = 0;
      while (start < name.size()) {
        const auto dot = name.find('.', start);
        const auto end = dot == std::string_view::npos ? name.size() : dot;
        const auto label = name.substr(start, end - start);
        if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-') return false;
        if (!std::all_of(label.begin(), label.end(), [](unsigned char ch) {
              return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                     (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
            })) {
          return false;
        }
        if (dot == std::string_view::npos) return true;
        start = dot + 1;
      }
      return false;
    }

    std::string
    normalized_name(std::string_view name) {
      if (!name.empty() && name.back() == '.') name.remove_suffix(1);
      std::string normalized;
      normalized.reserve(name.size());
      std::transform(name.begin(), name.end(), std::back_inserter(normalized), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
      });
      return normalized;
    }

    std::uint16_t
    read_u16(std::span<const std::uint8_t> packet, std::size_t offset) {
      return static_cast<std::uint16_t>((static_cast<std::uint16_t>(packet[offset]) << 8) | packet[offset + 1]);
    }

    bool
    read_name(std::span<const std::uint8_t> packet, std::size_t &offset, std::string &name) {
      std::size_t cursor = offset;
      std::size_t consumed = 0;
      std::size_t label_count = 0;
      bool jumped = false;
      name.clear();
      while (cursor < packet.size() && label_count <= 127) {
        const auto length = packet[cursor++];
        if ((length & 0xc0) == 0xc0) {
          if (cursor >= packet.size()) return false;
          const auto pointer = static_cast<std::size_t>(((length & 0x3f) << 8) | packet[cursor++]);
          if (pointer >= packet.size()) return false;
          if (!jumped) consumed = cursor;
          cursor = pointer;
          jumped = true;
          ++label_count;
          continue;
        }
        if ((length & 0xc0) != 0 || length > 63) return false;
        if (length == 0) {
          if (!jumped) consumed = cursor;
          offset = consumed;
          return true;
        }
        if (cursor + length > packet.size() || name.size() + length + (name.empty() ? 0 : 1) > 253) return false;
        if (!name.empty()) name.push_back('.');
        for (std::size_t index = 0; index < length; ++index) {
          const auto ch = packet[cursor + index];
          if (ch < 0x21 || ch > 0x7e) return false;
          name.push_back(static_cast<char>(std::tolower(ch)));
        }
        cursor += length;
        ++label_count;
      }
      return false;
    }

    bool
    read_txt_value(std::span<const std::uint8_t> packet, std::size_t start, std::size_t length, std::string &value) {
      const auto end = start + length;
      if (end > packet.size()) return false;
      value.clear();
      std::size_t offset = start;
      while (offset < end) {
        const auto chunk_size = packet[offset++];
        if (offset + chunk_size > end || value.size() + chunk_size > maximum_txt_value_size) return false;
        for (std::size_t index = 0; index < chunk_size; ++index) {
          const auto ch = packet[offset + index];
          if (ch < 0x20 || ch > 0x7e) return false;
          value.push_back(static_cast<char>(ch));
        }
        offset += chunk_size;
      }
      return true;
    }

    std::string
    normalized_content_type(const char *content_type) {
      if (!content_type) return {};
      std::string value(content_type);
      const auto separator = value.find(';');
      if (separator != std::string::npos) value.resize(separator);
      std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
      });
      return value;
    }

    std::vector<response_t>
    query_providers_in_parallel(std::string_view owner_name, std::span<const provider_t> selected,
                                bool require_dnssec) {
      if (selected.empty()) return {};
      auto io = std::make_shared<web::io_context>();
      std::vector<response_t> responses;
      auto remaining = selected.size();
      std::vector<std::shared_ptr<web::Client<web::HTTPS>>> clients;
      clients.reserve(selected.size());
      static std::atomic<std::uint32_t> query_ids { 0x4c31 };
      const auto query_id = static_cast<std::uint16_t>(query_ids.fetch_add(1, std::memory_order_relaxed));
      const auto packet = make_query(owner_name, query_id, require_dnssec);
      if (!packet) return {};
      const auto body = std::string(reinterpret_cast<const char *>(packet->data()), packet->size());
      const web::CaseInsensitiveMultimap headers {
        { "Content-Type", "application/dns-message" },
        { "Accept", "application/dns-message" },
      };
      for (const auto &provider : selected) {
        try {
          auto client = std::make_shared<web::Client<web::HTTPS>>(std::string(provider.authority), true);
          client->io_service = io;
          client->config.timeout = doh_request_timeout_ms / 1000;
          client->config.timeout_connect = doh_connect_timeout_ms / 1000;
          client->config.max_response_streambuf_size = maximum_dns_message_size;
          clients.push_back(client);
          client->request("POST", std::string(provider.target), body, headers,
            [io, &responses, &remaining, owner = std::string(owner_name), query_id, require_dnssec, provider_id = provider.id](auto response, const auto &error) {
              std::optional<response_t> parsed;
              if (!error && response && response->status_code.starts_with("200 ")) {
                const auto content_type = response->header.find("Content-Type");
                const auto content = response->content.string();
                if (content_type != response->header.end() && normalized_content_type(content_type->second.c_str()) == "application/dns-message" &&
                    content.size() <= maximum_dns_message_size) {
                  std::vector<std::uint8_t> bytes(content.begin(), content.end());
                  parsed = parse_response(bytes, owner, query_id);
                }
              }
              if (parsed && (!require_dnssec || parsed->authenticated_data) && parsed->records.size() == 1 && !parsed->records.front().empty()) {
                parsed->provider = provider_id;
                responses.push_back(std::move(*parsed));
              }
              if (--remaining == 0) io->stop();
            });
        }
        catch (...) {
          if (--remaining == 0) io->stop();
        }
      }
      io->run();
      return responses;
    }
  }  // namespace

  std::optional<std::vector<std::uint8_t>>
  make_query(std::string_view owner_name, std::uint16_t query_id, bool request_authenticated_data) {
    if (!valid_owner_name(owner_name)) return std::nullopt;
    if (owner_name.back() == '.') owner_name.remove_suffix(1);
    std::vector<std::uint8_t> packet(dns_header_size, 0);
    packet[0] = static_cast<std::uint8_t>(query_id >> 8);
    packet[1] = static_cast<std::uint8_t>(query_id & 0xff);
    packet[2] = 0x01;  // Recursion desired.
    if (request_authenticated_data) packet[3] = 0x20;  // Request authenticated-data status from the resolver.
    packet[5] = 0x01;  // One question.
    std::size_t start = 0;
    while (start < owner_name.size()) {
      const auto dot = owner_name.find('.', start);
      const auto end = dot == std::string_view::npos ? owner_name.size() : dot;
      const auto label = owner_name.substr(start, end - start);
      packet.push_back(static_cast<std::uint8_t>(label.size()));
      packet.insert(packet.end(), label.begin(), label.end());
      start = end + 1;
    }
    packet.push_back(0);
    packet.insert(packet.end(), { 0, 16, 0, 1 });  // TXT, IN.
    return packet;
  }

  std::optional<response_t>
  parse_response(std::span<const std::uint8_t> packet, std::string_view owner_name, std::uint16_t query_id) {
    if (packet.size() < dns_header_size || packet.size() > maximum_dns_message_size || !valid_owner_name(owner_name)) return std::nullopt;
    if (read_u16(packet, 0) != query_id) return std::nullopt;
    const auto flags = read_u16(packet, 2);
    if ((flags & 0x8000) == 0 || (flags & 0x7800) != 0 || (flags & 0x0200) != 0 || (flags & 0x000f) != 0) return std::nullopt;
    const auto questions = read_u16(packet, 4);
    const auto answers = read_u16(packet, 6);
    const auto authorities = read_u16(packet, 8);
    const auto additional = read_u16(packet, 10);
    if (questions != 1 || answers > maximum_answer_records || authorities > maximum_answer_records ||
        additional > maximum_answer_records || answers + authorities + additional > maximum_answer_records) {
      return std::nullopt;
    }

    std::size_t offset = dns_header_size;
    std::string name;
    if (!read_name(packet, offset, name) || normalized_name(name) != normalized_name(owner_name) || offset + 4 > packet.size() ||
        read_u16(packet, offset) != 16 || read_u16(packet, offset + 2) != 1) {
      return std::nullopt;
    }
    offset += 4;

    response_t response;
    response.authenticated_data = (flags & 0x0020) != 0;
    for (std::size_t index = 0; index < static_cast<std::size_t>(answers) + authorities + additional; ++index) {
      std::string record_name;
      if (!read_name(packet, offset, record_name) || offset + 10 > packet.size()) return std::nullopt;
      const auto type = read_u16(packet, offset);
      const auto record_class = read_u16(packet, offset + 2);
      const auto length = read_u16(packet, offset + 8);
      offset += 10;
      if (offset + length > packet.size()) return std::nullopt;
      const bool is_answer = index < answers;
      if (is_answer && type == 16 && record_class == 1 && normalized_name(record_name) == normalized_name(owner_name)) {
        std::string value;
        if (!read_txt_value(packet, offset, length, value)) return std::nullopt;
        response.records.push_back(std::move(value));
      }
      offset += length;
    }
    if (offset != packet.size()) return std::nullopt;
    return response;
  }

  std::optional<std::vector<std::string>>
  query(std::string_view owner_name) {
    if (!valid_owner_name(owner_name)) return std::nullopt;
    const auto responses = query_providers_in_parallel(owner_name, providers(), false);
    if (responses.empty()) return std::nullopt;
    return responses.front().records;
  }

  std::vector<response_t>
  query_all(std::string_view owner_name) {
    if (!valid_owner_name(owner_name)) return {};
    return query_providers_in_parallel(owner_name, providers(), false);
  }

  std::optional<response_t>
  query(std::string_view owner_name, provider_e provider_id, bool require_dnssec) {
    if (!valid_owner_name(owner_name)) return std::nullopt;
    const auto provider = std::find_if(providers().begin(), providers().end(), [&](const auto &entry) {
      return entry.id == provider_id;
    });
    if (provider == providers().end()) return std::nullopt;

    const std::array selected { *provider };
    const auto responses = query_providers_in_parallel(owner_name, selected, require_dnssec);
    if (responses.empty()) return std::nullopt;
    return responses.front();
  }
}  // namespace alkaidlab::dns
