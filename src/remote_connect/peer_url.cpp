#include "peer_url.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <iterator>

#include <boost/asio/ip/address.hpp>

#ifdef _WIN32
  #include <windows.h>
#else
  #include <memory>
  #include <unicode/uidna.h>
#endif

namespace remote_connect {
  namespace {
    // Convert the whole name so IDNA maps case, NFC and Unicode dot separators
    // before applying DNS label and wire length limits.
    std::optional<std::string>
    ascii_hostname(std::string_view input) {
      if (input.empty() || input.contains("\u200c") || input.contains("\u200d")) return std::nullopt;
#ifdef _WIN32
      std::array<wchar_t, 320> unicode;
      const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, input.data(), static_cast<int>(input.size()),
        unicode.data(), static_cast<int>(unicode.size()));
      if (!count) return std::nullopt;
      std::array<wchar_t, 254> ascii;
      const int length = IdnToAscii(IDN_USE_STD3_ASCII_RULES, unicode.data(), count, ascii.data(), static_cast<int>(ascii.size()));
      if (!length) return std::nullopt;
      std::string result;
      result.reserve(length);
      for (int i = 0; i < length; ++i) {
        const auto ch = ascii[i];
        result.push_back(static_cast<char>(ch >= L'A' && ch <= L'Z' ? ch + (L'a' - L'A') : ch));
      }
#else
      UErrorCode error = U_ZERO_ERROR;
      constexpr auto options = UIDNA_USE_STD3_RULES | UIDNA_CHECK_BIDI | UIDNA_CHECK_CONTEXTJ | UIDNA_NONTRANSITIONAL_TO_ASCII;
      const std::unique_ptr<UIDNA, decltype(&uidna_close)> idna(uidna_openUTS46(options, &error), uidna_close);
      if (U_FAILURE(error) || !idna) return std::nullopt;
      UIDNAInfo info = UIDNA_INFO_INITIALIZER;
      std::array<char, 255> ascii;
      const auto length = uidna_nameToASCII_UTF8(idna.get(), input.data(), static_cast<std::int32_t>(input.size()),
        ascii.data(), static_cast<std::int32_t>(ascii.size()), &info, &error);
      if (U_FAILURE(error) || info.errors || length <= 0) return std::nullopt;
      std::string result(ascii.data(), length);
#endif
      if (result.back() == '.') result.pop_back();
      if (result.empty() || result.size() > 253 || result.back() == '.') return std::nullopt;
      return result;
    }
  }

  std::optional<std::string>
  normalize_peer_url(std::string_view peer) {
    if (peer.empty() || peer.size() > 320 || peer.contains('\0')) return std::nullopt;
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
        const auto normalized = ascii_hostname(host_text);
        if (!normalized) return std::nullopt;
        host = *normalized;
      }
    }

    unsigned int port = 0;
    const auto parsed = std::from_chars(port_text.data(), port_text.data() + port_text.size(), port);
    if (port_text.empty() || parsed.ec != std::errc {} || parsed.ptr != port_text.data() + port_text.size() || port == 0 || port > 65535) return std::nullopt;
    return normalized_scheme + "://" + (ipv6 ? "[" + host + "]" : host) + ":" + std::to_string(port);
  }
}
