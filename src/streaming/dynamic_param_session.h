/**
 * @file src/streaming/dynamic_param_session.h
 * @brief Select a running media session for a paired NVHTTP request.
 */
#pragma once

#include <cstddef>
#include <span>
#include <string_view>

namespace streaming {
  // NVHTTP reports these codes in the XML body.
  enum class dynamic_param_session_status_e {
    matched = 200,
    not_found = 404,
    ambiguous = 409,
  };

  struct dynamic_param_candidate_t {
    std::string_view client_cert_uuid;
    std::string_view client_name;
    bool running = false;
    bool control_only = false;
    bool has_bitrate_budget = false;
  };

  struct dynamic_param_session_match_t {
    dynamic_param_session_status_e status = dynamic_param_session_status_e::not_found;
    std::size_t index = 0;  ///< Valid when status is matched.
  };

  inline dynamic_param_session_match_t
  select_dynamic_param_session(std::span<const dynamic_param_candidate_t> sessions, std::string_view client_cert_uuid, std::string_view client_name) {
    if (client_cert_uuid.empty()) return {};

    std::size_t owned_count = 0;
    std::size_t owned_index = 0;
    std::size_t named_count = 0;
    std::size_t named_index = 0;
    const bool has_name_hint = !client_name.empty() && client_name != "unknown";
    for (std::size_t i = 0; i < sessions.size(); ++i) {
      const auto &session = sessions[i];
      if (session.client_cert_uuid != client_cert_uuid || !session.running || session.control_only || !session.has_bitrate_budget) continue;

      owned_index = i;
      ++owned_count;
      if (has_name_hint && session.client_name == client_name) {
        named_index = i;
        ++named_count;
      }
    }

    if (owned_count == 0) return {};
    if (owned_count == 1) return { dynamic_param_session_status_e::matched, owned_index };
    if (named_count == 1) return { dynamic_param_session_status_e::matched, named_index };
    return { dynamic_param_session_status_e::ambiguous };
  }
}  // namespace streaming
