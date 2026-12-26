#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace remote_connect {
  // Normalizes supported EasyTier peer endpoints and defaults bare addresses to UDP.
  std::optional<std::string>
  normalize_peer_url(std::string_view peer);
}
