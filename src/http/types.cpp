#include "types.h"
#include <algorithm>
#include <boost/beast/http/status.hpp>
#include <limits>
#include <openssl/evp.h>
#include <stdexcept>

namespace web {
  std::string
  Percent::encode(std::string_view value) {
    constexpr char hex[] = "0123456789ABCDEF";
    std::string result;
    for (const unsigned char c : value) {
      if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~')
        result += c;
      else {
        result += '%';
        result += hex[c >> 4];
        result += hex[c & 15];
      }
    }
    return result;
  }
  std::string
  Percent::decode(std::string_view value) {
    const auto digit = [](char c) -> int {
      if (c >= '0' && c <= '9') return c - '0';
      if (c >= 'a' && c <= 'f') return c - 'a' + 10;
      if (c >= 'A' && c <= 'F') return c - 'A' + 10;
      return -1;
    };
    std::string result;
    for (size_t i = 0; i < value.size(); ++i) {
      if (value[i] == '%' && i + 2 < value.size() && digit(value[i + 1]) >= 0 && digit(value[i + 2]) >= 0) {
        result += static_cast<char>((digit(value[i + 1]) << 4) | digit(value[i + 2]));
        i += 2;
      }
      else
        result += value[i] == '+' ? ' ' : value[i];
    }
    return result;
  }
  CaseInsensitiveMultimap
  parse_query(std::string_view query) {
    CaseInsensitiveMultimap result;
    while (!query.empty()) {
      const auto end = query.find('&');
      const auto item = query.substr(0, end);
      const auto equal = item.find('=');
      if (!item.empty()) result.emplace(Percent::decode(item.substr(0, equal)), equal == std::string_view::npos ? "" : Percent::decode(item.substr(equal + 1)));
      if (end == std::string_view::npos) break;
      query.remove_prefix(end + 1);
    }
    return result;
  }
  std::string
  status_code(StatusCode status) {
    return std::to_string(static_cast<unsigned>(status)) + ' ' + std::string(boost::beast::http::obsolete_reason(status));
  }

  std::string
  encode_base64(std::span<const unsigned char> bytes) {
    if (bytes.empty()) {
      return {};
    }
    // EVP_EncodeBlock takes and returns an int. Bound the expanded size too.
    constexpr size_t max_input = std::numeric_limits<int>::max() / 4 * 3;
    if (bytes.size() > max_input) {
      throw std::length_error("Base64 input too large");
    }

    const auto size = 4 * ((bytes.size() + 2) / 3);
    std::string result(size + 1, '\0');  // OpenSSL appends a NUL.
    const int written = EVP_EncodeBlock(reinterpret_cast<unsigned char *>(result.data()), bytes.data(), static_cast<int>(bytes.size()));
    if (written != static_cast<int>(size)) {
      throw std::runtime_error("Base64 encoding failed");
    }
    result.resize(size);
    return result;
  }

  std::string
  encode_base64(std::string_view value) {
    return encode_base64(std::span { reinterpret_cast<const unsigned char *>(value.data()), value.size() });
  }

  std::string
  encode_base64url(std::string_view value) {
    auto result = encode_base64(value);
    while (!result.empty() && result.back() == '=') {
      result.pop_back();
    }
    std::replace(result.begin(), result.end(), '+', '-');
    std::replace(result.begin(), result.end(), '/', '_');
    return result;
  }

  std::string
  decode_base64(std::string_view value) {
    if (value.empty()) return {};
    if (value.size() % 4 || value.size() > static_cast<size_t>(std::numeric_limits<int>::max())) throw std::invalid_argument("Invalid Base64 input size");
    std::string result(value.size() / 4 * 3, '\0');
    const int length = EVP_DecodeBlock(reinterpret_cast<unsigned char *>(result.data()), reinterpret_cast<const unsigned char *>(value.data()), static_cast<int>(value.size()));
    if (length < 0) throw std::invalid_argument("Invalid Base64 input");
    const size_t padding = (value.back() == '=') + (value.size() > 1 && value[value.size() - 2] == '=');
    result.resize(static_cast<size_t>(length) - padding);
    return result;
  }

  std::string
  decode_base64url(std::string_view value) {
    if (value.empty()) {
      return {};
    }
    constexpr auto max_size = static_cast<size_t>(std::numeric_limits<int>::max()) / 4 * 4;
    if (value.size() > max_size) {
      throw std::invalid_argument("Base64URL input too large");
    }
    const auto data = value.substr(0, value.find('='));
    const auto suffix = value.substr(data.size());
    const auto padding = (4 - data.size() % 4) % 4;
    if (padding == 3 || (!suffix.empty() && (suffix.size() != padding || suffix.find_first_not_of('=') != std::string_view::npos))) {
      throw std::invalid_argument("Invalid Base64URL padding");
    }

    constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    // Unused bits in the last sextet must be zero (RFC 4648 section 3.5).
    if (padding && (alphabet.find(data.back()) & ((1u << (2 * padding)) - 1))) {
      throw std::invalid_argument("Non-canonical Base64URL input");
    }
    std::string standard;
    standard.reserve(data.size() + padding);
    for (const char c : data) {
      if (c == '-' || c == '_') {
        standard += c == '-' ? '+' : '/';
      } else if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
        standard += c;
      } else {
        throw std::invalid_argument("Invalid Base64URL character");
      }
    }
    standard.append(padding, '=');
    return decode_base64(standard);
  }
}  // namespace web
