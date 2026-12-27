/**
 * @file src/nvhttp/easytier_enrollment.cpp
 * @brief LAN enrollment on the paired GameStream TLS listener.
 */
#include "easytier_enrollment.h"

#include <string>
#include <unordered_set>

#include "src/config.h"
#include "src/remote_connect/lan_access.h"
#include "src/remote_connect/service.h"
#include "src/tray/tray_state.h"

namespace nvhttp::easytier_enrollment {
  namespace {
    using json = nlohmann::json;
    using web::StatusCode;

    const web::CaseInsensitiveMultimap response_headers {
      { "Content-Type", "application/json" },
      { "Cache-Control", "no-store" },
    };

    void
    write_json(const resp_https_t &response, StatusCode status, const json &body,
               const web::CaseInsensitiveMultimap &headers = response_headers) {
      response->write(status, body.dump(), headers);
    }

    std::optional<remote_connect::lan_client_identity_t>
    lan_identity(const req_https_t &request) {
      if (!request || !remote_connect::lan_access::allowed(request->local_endpoint().address(), request->remote_endpoint().address())) {
        return std::nullopt;
      }

      const auto uuid = get_client_cert_uuid_from_request(request);
      const auto digest = remote_connect::parse_lan_hex(request->certificate_sha256);
      if (uuid.empty() || !digest || !client_certificate_matches(uuid, *digest)) {
        return std::nullopt;
      }
      return remote_connect::lan_client_identity_t { uuid, *digest };
    }

    std::optional<json>
    parse_request(const req_https_t &request) {
      const auto body = request->content.string();
      if (body.size() > 4096) {
        return std::nullopt;
      }

      std::unordered_set<std::string> keys;
      bool duplicate = false;
      const auto collect_keys = [&](int, json::parse_event_t event, json &part) {
        if (event == json::parse_event_t::key && !keys.insert(part.get<std::string>()).second) {
          duplicate = true;
        }
        return true;
      };
      auto input = json::parse(body, collect_keys, false);
      if (!input.is_object() || duplicate) {
        return std::nullopt;
      }
      return input;
    }

    std::optional<remote_connect::lan_bytes_t>
    read_hex(const json &input, const char *name) {
      const auto value = input.find(name);
      if (value == input.end() || !value->is_string()) {
        return std::nullopt;
      }
      return remote_connect::parse_lan_hex(value->get_ref<const std::string &>());
    }
  }  // namespace

  void
  challenge(resp_https_t response, req_https_t request) {
    if (!remote_connect::enabled()) {
      return write_json(response, StatusCode::not_found, { { "error", "not_found" } });
    }
    const auto identity = lan_identity(request);
    if (!identity) {
      write_json(response, StatusCode::forbidden, { { "error", "paired_lan_required" } });
      return;
    }

    const auto input = parse_request(request);
    if (!input || !input->empty()) {
      write_json(response, StatusCode::bad_request, { { "error", "invalid_request" } });
      return;
    }

    const auto issued = remote_connect::issue_lan_challenge(*identity);
    if (!issued) {
      write_json(response, StatusCode::service_unavailable, { { "error", "remote_access_unavailable" } });
      return;
    }

    auto headers = response_headers;
    headers.emplace("X-EasyTier-Enrollment-Approval", "1");
    write_json(response, StatusCode::ok, {
                                           { "version", 1 },
                                           { "peer_list_version", 1 },
                                           { "challenge", remote_connect::format_lan_hex(issued->challenge) },
                                           { "host_ephemeral_public_key", remote_connect::format_lan_hex(issued->host_ephemeral_public_key) },
                                         },
      headers);
  }

  void
  complete(resp_https_t response, req_https_t request) {
    if (!remote_connect::enabled()) {
      return write_json(response, StatusCode::not_found, { { "error", "not_found" } });
    }
    const auto identity = lan_identity(request);
    if (!identity) {
      write_json(response, StatusCode::forbidden, { { "error", "paired_lan_required" } });
      return;
    }

    const auto input = parse_request(request);
    if (!input || input->size() != 4 || !input->contains("version") ||
        !(*input)["version"].is_number_integer() || (*input)["version"] != 1) {
      write_json(response, StatusCode::bad_request, { { "error", "invalid_request" } });
      return;
    }

    const auto challenge_bytes = read_hex(*input, "challenge");
    const auto device_key = read_hex(*input, "client_public_key");
    const auto proof = read_hex(*input, "proof");
    if (!challenge_bytes || !device_key || !proof) {
      write_json(response, StatusCode::bad_request, { { "error", "invalid_encoding" } });
      return;
    }

    std::string approval_code;
    std::string new_approval_id;
    const auto result = remote_connect::complete_lan_enrollment(
      *identity, *challenge_bytes, *device_key, *proof, approval_code, &new_approval_id);
    if (!new_approval_id.empty()) {
      const auto clients = nvhttp::get_all_clients();
      std::string name;
      for (const auto &client : clients) {
        if (client.value("uuid", std::string {}) == identity->uuid) {
          name = client.value("name", std::string {});
          break;
        }
      }
      const auto &locale = config::sunshine.locale;
      const std::string title = locale == "zh" ? "允许此设备异地直连" : locale == "zh_TW" ? "允許此裝置遠端直連" : "Allow remote direct connections";
      const std::string message = locale == "zh" ? "点击核对设备并完成一次性确认。" : locale == "zh_TW" ? "點擊核對裝置並完成一次性確認。" : "Click to verify the device and approve it once.";
      const auto heading = name.empty() ? title : title + " · " + name;
      tray_state::set_notification(heading, message, "locked", "open_remote-approval/" + new_approval_id);
    }
    if (!approval_code.empty()) {
      auto headers = response_headers;
      headers.emplace("X-EasyTier-Approval-Code", approval_code);
      write_json(response, StatusCode::conflict, { { "error", "approval_required" } }, headers);
      return;
    }
    if (!result) {
      write_json(response, StatusCode::forbidden, { { "error", "enrollment_rejected" } });
      return;
    }

    const auto &peers = result->discovery_peers;
    json response_body {
      { "version", 1 },
      { "network_name", result->network_name },
      { "host_public_key", result->host_public_key },
      { "client_public_key", result->client_public_key },
      { "client_private_key", result->client_private_key },
      { "host_virtual_ipv4", result->host_virtual_ipv4 },
      { "client_virtual_ipv4", result->client_virtual_ipv4 },
      { "discovery_peers", peers },
      { "http_port", result->http_port },
    };
    write_json(response, StatusCode::ok, response_body);
  }
}  // namespace nvhttp::easytier_enrollment
