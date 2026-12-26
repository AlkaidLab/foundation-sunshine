#include "peer_url.h"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <cstdint>
#include <iterator>
#include <limits>
#include <vector>

#include <boost/asio/ip/address.hpp>

namespace remote_connect {
  namespace {
    std::optional<std::vector<std::uint32_t>>
    decode_utf8(std::string_view input) {
      std::vector<std::uint32_t> output;
      for (std::size_t index = 0; index < input.size();) {
        const auto first = static_cast<unsigned char>(input[index]);
        std::uint32_t code_point = 0;
        std::size_t count = 0;
        if (first < 0x80) {
          code_point = first;
          count = 1;
        } else if ((first & 0xe0) == 0xc0) {
          code_point = first & 0x1f;
          count = 2;
        } else if ((first & 0xf0) == 0xe0) {
          code_point = first & 0x0f;
          count = 3;
        } else if ((first & 0xf8) == 0xf0) {
          code_point = first & 0x07;
          count = 4;
        } else {
          return std::nullopt;
        }
        if (index + count > input.size()) return std::nullopt;
        for (std::size_t offset = 1; offset < count; ++offset) {
          const auto next = static_cast<unsigned char>(input[index + offset]);
          if ((next & 0xc0) != 0x80) return std::nullopt;
          code_point = (code_point << 6) | (next & 0x3f);
        }
        if ((count == 2 && code_point < 0x80) || (count == 3 && code_point < 0x800) ||
            (count == 4 && code_point < 0x10000) || code_point > 0x10ffff ||
            (code_point >= 0xd800 && code_point <= 0xdfff) || (code_point >= 0xfdd0 && code_point <= 0xfdef) ||
            (code_point & 0xffff) >= 0xfffe || code_point <= 0x20 || code_point == 0x7f ||
            code_point == 0x200c || code_point == 0x200d) return std::nullopt;
        output.push_back(code_point);
        index += count;
      }
      return output;
    }

    char
    punycode_digit(std::uint32_t value) {
      return static_cast<char>(value < 26 ? 'a' + value : '0' + (value - 26));
    }

    std::uint32_t
    adapt_bias(std::uint64_t delta, std::uint64_t points, bool first_time) {
      delta = first_time ? delta / 700 : delta / 2;
      delta += delta / points;
      std::uint32_t bias = 0;
      while (delta > 455) {
        delta /= 35;
        bias += 36;
      }
      return bias + static_cast<std::uint32_t>((36 * delta) / (delta + 38));
    }

    std::optional<std::string>
    punycode_label(std::string_view label) {
      const auto decoded = decode_utf8(label);
      if (!decoded || decoded->empty()) return std::nullopt;
      std::string output;
      std::size_t basic_count = 0;
      for (const auto code_point : *decoded) {
        if (code_point < 0x80) {
          const auto ch = static_cast<unsigned char>(code_point);
          if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                (ch >= '0' && ch <= '9') || ch == '-')) return std::nullopt;
          output.push_back(static_cast<char>(std::tolower(ch)));
          ++basic_count;
        }
      }
      std::size_t handled = basic_count;
      if (basic_count == decoded->size()) {
        if (output.empty() || output.size() > 63 || output.front() == '-' || output.back() == '-') return std::nullopt;
        return output;
      }
      if (basic_count) output.push_back('-');
      std::uint64_t delta = 0;
      std::uint32_t code_point = 128;
      std::uint32_t bias = 72;
      while (handled < decoded->size()) {
        auto next = std::numeric_limits<std::uint32_t>::max();
        for (const auto current : *decoded) {
          if (current >= code_point) next = std::min(next, current);
        }
        if (next == std::numeric_limits<std::uint32_t>::max()) return std::nullopt;
        if (next < code_point || static_cast<std::uint64_t>(next - code_point) >
                                   (std::numeric_limits<std::uint64_t>::max() - delta) / (handled + 1)) return std::nullopt;
        delta += static_cast<std::uint64_t>(next - code_point) * (handled + 1);
        code_point = next;
        for (const auto current : *decoded) {
          if (current < code_point) {
            if (delta == std::numeric_limits<std::uint64_t>::max()) return std::nullopt;
            ++delta;
          }
          if (current != code_point) continue;
          auto quotient = delta;
          for (std::uint32_t k = 36;; k += 36) {
            const auto threshold = k <= bias ? 1U : k >= bias + 26 ? 26U : k - bias;
            if (quotient < threshold) break;
            const auto digit = threshold + static_cast<std::uint32_t>((quotient - threshold) % (36 - threshold));
            output.push_back(punycode_digit(digit));
            quotient = (quotient - threshold) / (36 - threshold);
            if (output.size() > 59) return std::nullopt;
          }
          if (quotient >= 36) return std::nullopt;
          output.push_back(punycode_digit(static_cast<std::uint32_t>(quotient)));
          bias = adapt_bias(delta, handled + 1, handled == basic_count);
          delta = 0;
          ++handled;
        }
        if (delta == std::numeric_limits<std::uint64_t>::max() || code_point == 0x10ffff) return std::nullopt;
        ++delta;
        ++code_point;
      }
      output.insert(0, "xn--");
      if (output.size() > 63 || output.front() == '-' || output.back() == '-') return std::nullopt;
      return output;
    }

    bool
    valid_hostname(std::string_view hostname) {
      if (!hostname.empty() && hostname.back() == '.') hostname.remove_suffix(1);
      if (hostname.empty() || hostname.size() > 253) return false;
      std::string ascii_hostname;
      std::size_t label_start = 0;
      while (label_start < hostname.size()) {
        const auto dot = hostname.find('.', label_start);
        const auto label_end = dot == std::string_view::npos ? hostname.size() : dot;
        const auto label = hostname.substr(label_start, label_end - label_start);
        const auto encoded = punycode_label(label);
        if (!encoded) return false;
        if (!ascii_hostname.empty()) ascii_hostname.push_back('.');
        ascii_hostname += *encoded;
        if (dot == std::string_view::npos) break;
        label_start = dot + 1;
      }
      return !ascii_hostname.empty() && ascii_hostname.size() <= 253;
    }

    std::string
    map_idn_dot_separators(std::string_view hostname) {
      std::string mapped;
      mapped.reserve(hostname.size());
      for (std::size_t index = 0; index < hostname.size();) {
        const auto remaining = hostname.substr(index);
        if (remaining.starts_with("\xE3\x80\x82") || remaining.starts_with("\xEF\xBC\x8E") ||
            remaining.starts_with("\xEF\xBD\xA1")) {
          mapped.push_back('.');
          index += 3;
        }
        else {
          mapped.push_back(hostname[index]);
          ++index;
        }
      }
      return mapped;
    }
  }

  std::optional<std::string>
  normalize_peer_url(std::string_view peer) {
    if (peer.empty() || peer.size() > 320) return std::nullopt;
    const auto delimiter = peer.find("://");
    if (delimiter == std::string_view::npos) return normalize_peer_url("udp://" + std::string(peer));
    const auto scheme = peer.substr(0, delimiter);
    std::string normalized_scheme;
    normalized_scheme.reserve(scheme.size());
    std::transform(scheme.begin(), scheme.end(), std::back_inserter(normalized_scheme), [](unsigned char ch) {
      return static_cast<char>(std::tolower(ch));
    });
    if (normalized_scheme != "udp" && normalized_scheme != "tcp") return std::nullopt;
    const auto authority = peer.substr(delimiter + 3);
    if (authority.empty() || authority.find_first_of("/@?#\\\t\r\n ") != std::string_view::npos) return std::nullopt;

    std::string host;
    std::string_view port_text;
    bool ipv6 = false;
    if (authority.front() == '[') {
      const auto close = authority.find(']');
      if (close == std::string_view::npos || close + 1 >= authority.size() || authority[close + 1] != ':') return std::nullopt;
      boost::system::error_code error;
      const auto address = boost::asio::ip::make_address_v6(authority.substr(1, close - 1), error);
      if (error) return std::nullopt;
      host = address.to_string();
      port_text = authority.substr(close + 2);
      ipv6 = true;
    }
    else {
      const auto colon = authority.rfind(':');
      if (colon == std::string_view::npos || authority.find(':') != colon) return std::nullopt;
      const auto host_text = authority.substr(0, colon);
      port_text = authority.substr(colon + 1);
      boost::system::error_code error;
      const auto address = boost::asio::ip::make_address(host_text, error);
      if (!error) host = address.to_string();
      else {
        auto normalized_host = map_idn_dot_separators(host_text);
        if (!normalized_host.empty() && normalized_host.back() == '.') normalized_host.pop_back();
        if (!valid_hostname(normalized_host)) return std::nullopt;
        std::size_t label_start = 0;
        while (label_start < normalized_host.size()) {
          const auto dot = normalized_host.find('.', label_start);
          const auto label_end = dot == std::string::npos ? normalized_host.size() : dot;
          const auto label = punycode_label(std::string_view(normalized_host).substr(label_start, label_end - label_start));
          if (!label) return std::nullopt;
          if (!host.empty()) host.push_back('.');
          host += *label;
          if (dot == std::string::npos) break;
          label_start = dot + 1;
        }
      }
    }

    unsigned int port = 0;
    const auto parsed = std::from_chars(port_text.data(), port_text.data() + port_text.size(), port);
    if (port_text.empty() || parsed.ec != std::errc {} || parsed.ptr != port_text.data() + port_text.size() || port == 0 || port > 65535) return std::nullopt;
    return normalized_scheme + "://" + (ipv6 ? "[" + host + "]" : host) + ":" + std::to_string(port);
  }
}
