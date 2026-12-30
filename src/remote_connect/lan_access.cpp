#ifdef _WIN32
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #include <iphlpapi.h>
  #include <netioapi.h>
  #include <windows.h>
#endif

#include "lan_access.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <optional>
#include <string>

namespace remote_connect::lan_access {
  namespace {
    namespace ip = boost::asio::ip;

    std::optional<ip::address_v4>
    as_v4(const ip::address &address) {
      if (address.is_v4()) return address.to_v4();
      if (address.is_v6() && address.to_v6().is_v4_mapped()) return ip::make_address_v4(ip::v4_mapped, address.to_v6());
      return std::nullopt;
    }

    bool
    private_v4(const ip::address_v4 &address) {
      const auto b = address.to_bytes();
      return b[0] == 10 || (b[0] == 172 && b[1] >= 16 && b[1] <= 31) || (b[0] == 192 && b[1] == 168);
    }

    bool
    has_word(std::string_view text, std::string_view word) {
      for (std::size_t pos = text.find(word); pos != std::string_view::npos; pos = text.find(word, pos + 1)) {
        const auto alnum = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };
        if ((pos == 0 || !alnum(text[pos - 1])) && (pos + word.size() == text.size() || !alnum(text[pos + word.size()]))) return true;
      }
      return false;
    }

#ifdef _WIN32
    std::optional<std::string>
    narrow(const wchar_t *value) {
      if (!value || !*value) return std::nullopt;
      const auto length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value, -1, nullptr, 0, nullptr, nullptr);
      if (length <= 1) return std::nullopt;
      std::string out(static_cast<std::size_t>(length), '\0');
      if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value, -1, out.data(), length, nullptr, nullptr) != length) return std::nullopt;
      out.pop_back();
      return out;
    }

    std::optional<std::vector<interface_address_t>>
    interface_addresses() {
      ULONG size = 16384;
      std::vector<unsigned char> buffer(size);
      ULONG status = ERROR_BUFFER_OVERFLOW;
      for (int attempt = 0; attempt < 3; ++attempt) {
        status = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                      nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buffer.data()), &size);
        if (status != ERROR_BUFFER_OVERFLOW) break;
        if (size == 0 || size > 16 * 1024 * 1024) return std::nullopt;
        buffer.resize(size);
      }
      if (status != NO_ERROR) return std::nullopt;

      std::vector<interface_address_t> out;
      for (auto *adapter = reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buffer.data()); adapter; adapter = adapter->Next) {
        MIB_IF_ROW2 row {};
        row.InterfaceLuid = adapter->Luid;
        const bool row_ok = GetIfEntry2(&row) == NO_ERROR;
        const bool physical = row_ok && row.InterfaceAndOperStatusFlags.HardwareInterface &&
                              (adapter->IfType == IF_TYPE_ETHERNET_CSMACD || adapter->IfType == IF_TYPE_IEEE80211);
        const auto name = narrow(adapter->FriendlyName);
        const auto description = narrow(adapter->Description);
        // If either identifying string cannot be read, do not rely on type or
        // hardware flags alone to exclude a renamed EasyTier tunnel.
        const bool excluded = !name || !description || excluded_adapter_text(*name + " " + *description);
        for (auto *entry = adapter->FirstUnicastAddress; entry; entry = entry->Next) {
          const auto *sa = entry->Address.lpSockaddr;
          if (!sa || sa->sa_family != AF_INET || entry->Address.iSockaddrLength < static_cast<int>(sizeof(sockaddr_in))) continue;
          const auto *v4 = reinterpret_cast<const sockaddr_in *>(sa);
          ip::address_v4::bytes_type bytes {};
          std::memcpy(bytes.data(), &v4->sin_addr, bytes.size());
          out.push_back({ ip::address_v4(bytes), entry->OnLinkPrefixLength,
                          adapter->OperStatus == IfOperStatusUp && row_ok && row.OperStatus == IfOperStatusUp && entry->DadState == IpDadStatePreferred,
                          physical, excluded, name.value_or("") });
        }
      }
      return out;
    }
#endif
  }  // namespace

  bool
  excluded_adapter_text(std::string_view text) {
    std::string lower(text);
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (const auto part : { "easytier", "easy tier", "wintun", "tunnel", "wireguard", "tailscale", "zerotier", "zero tier",
                             "netbird", "hyper-v", "vethernet", "vmware", "virtualbox", "virtual", "loopback", "clash", "sing-box", "v2ray", "openvpn" }) {
      if (lower.find(part) != std::string::npos) return true;
    }
    for (const auto word : { "tap", "tun", "vpn", "utun", "meta" }) {
      if (has_word(lower, word)) return true;
    }
    return false;
  }

  bool
  allowed_for_interfaces(const ip::address &local, const ip::address &remote,
                         const std::vector<interface_address_t> &interfaces,
                         const std::optional<tunnel_scope_t> &tunnel) noexcept {
    try {
      const auto own = as_v4(local);
      const auto peer = as_v4(remote);
      if (!own || !peer || *own == *peer) return false;

      const interface_address_t *match = nullptr;
      for (const auto &entry : interfaces) {
        if (entry.address != *own) continue;
        if (match) return false;
        match = &entry;
      }
      if (!match || !match->up) return false;

      if (tunnel && match->address == tunnel->host) {
        // A virtual/unknown adapter alone is never evidence of our tunnel.
        if (match->physical || match->prefix_length != 24 || tunnel->adapter_name.empty() ||
            match->adapter_name != tunnel->adapter_name) {
          return false;
        }
      }
      else {
        if (match->excluded || !match->physical) {
          return false;
        }
        if (!private_v4(*own) || !private_v4(*peer)) return false;
      }

      if (match->prefix_length == 0 || match->prefix_length > 30) return false;

      const std::uint32_t mask = UINT32_MAX << (32 - match->prefix_length);
      const auto own_value = own->to_uint();
      const auto peer_value = peer->to_uint();
      const auto network = own_value & mask;
      const auto broadcast = network | ~mask;
      return (peer_value & mask) == network && own_value != network && own_value != broadcast &&
             peer_value != network && peer_value != broadcast;
    }
    catch (...) {
      return false;
    }
  }

  connection_source_t
  classify(const ip::address &local, const ip::address &remote, const std::optional<tunnel_scope_t> &tunnel,
           const std::vector<interface_address_t> &interfaces) {
    connection_source_t source;
    const auto peer = as_v4(remote);
    source.address = peer ? peer->to_string() : remote.to_string();
    if (!allowed_for_interfaces(local, remote, interfaces, tunnel)) return source;
    if (tunnel && as_v4(local) == tunnel->host) {
      source.kind = source_kind_e::overlay;
      source.provider = tunnel->provider;
    } else {
      source.kind = source_kind_e::lan;
    }
    return source;
  }

  connection_source_t
  classify(const ip::address &local, const ip::address &remote, const std::optional<tunnel_scope_t> &tunnel) {
#ifdef _WIN32
    try {
      if (const auto interfaces = interface_addresses()) return classify(local, remote, tunnel, *interfaces);
    }
    catch (...) {
      // Keep ordinary pairing available, but never authorize an unverified interface.
    }
#endif
    return classify(local, remote, tunnel, {});
  }
}  // namespace remote_connect::lan_access
