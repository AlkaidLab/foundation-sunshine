/**
 * @file src/http/types.h
 * @brief Application HTTP values, independent of listener and TLS policy.
 */
#pragma once
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/system/error_code.hpp>
#include <chrono>
#include <map>
#include <regex>
#include <span>
#include <sstream>
#include <string>
#include <string_view>

namespace web {
  using error_code = boost::system::error_code;
  using StatusCode = boost::beast::http::status;
  struct HTTP {};
  struct HTTPS {};
  struct PairedHTTPS {};

  struct CaseInsensitiveLess {
    bool
    operator()(std::string_view left, std::string_view right) const {
      const auto lower = [](unsigned char c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; };
      return std::lexicographical_compare(left.begin(), left.end(), right.begin(), right.end(), [&](unsigned char a, unsigned char b) { return lower(a) < lower(b); });
    }
  };
  using CaseInsensitiveMultimap = std::multimap<std::string, std::string, CaseInsensitiveLess>;

  // Query names are case sensitive. Headers and legacy GameStream
  // parameters retain their case-insensitive lookup and duplicate keys.
  using QueryParams = std::multimap<std::string, std::string>;

  struct Percent {
    static std::string
    encode(std::string_view value);
    // Decode one UTF-8 component. Only form-style query fields map '+' to space.
    // Invalid escapes, invalid UTF-8 and embedded NUL throw std::invalid_argument.
    static std::string
    decode_path(std::string_view value);
    static std::string
    decode_query(std::string_view value);
    static std::string
    decode(std::string_view value) { return decode_path(value); }
  };
  bool
  valid_request_target(std::string_view target);
  QueryParams
  parse_query(std::string_view query);
  std::string
  status_code(StatusCode status);
  // RFC 4648 section 4. Both overloads accept arbitrary bytes, including NUL.
  std::string
  encode_base64(std::span<const unsigned char> bytes);
  std::string
  encode_base64(std::string_view value);
  std::string
  decode_base64(std::string_view value);
  // RFC 4648 section 5, without trailing padding.
  std::string
  encode_base64url(std::string_view value);
  // Accept canonical Base64URL with or without the full trailing padding.
  // Malformed input throws std::invalid_argument.
  std::string
  decode_base64url(std::string_view value);

  class Content: public std::istringstream {
  public:
    using std::istringstream::istringstream;
    size_t
    size() const { return str().size(); }
    std::string
    string() const { return str(); }
  };

  struct Request {
    std::string method, path, query_string, http_version;
    Content content;
    CaseInsensitiveMultimap header;
    std::smatch path_match;
    std::chrono::system_clock::time_point header_read_time;
    bool keep_alive = false;
    unsigned version = 11;
    // Set only by the successful TLS peer policy, carried by this connection
    // across keep-alive requests. Never read identity from HTTP headers.
    std::string client_uuid;
    std::string certificate_sha256;
    boost::asio::ip::tcp::endpoint remote, local;
    auto
    remote_endpoint() const noexcept { return remote; }
    auto
    local_endpoint() const noexcept { return local; }
    QueryParams
    parse_query_string() const { return parse_query(query_string); }
    CaseInsensitiveMultimap
    parse_query_string_ci() const;
  };
}  // namespace web
