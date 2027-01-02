/**
 * @file src/nvhttp/easytier_enrollment.cpp
 * @brief LAN enrollment on the paired GameStream TLS listener.
 */
#include "easytier_enrollment.h"

#include <string>
#include <unordered_set>
#include <utility>

#include "src/config.h"
#include "src/remote_connect/lan_access.h"
#include "src/remote_connect/enrollment_json.h"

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
      if (!request) return std::nullopt;
      auto source = remote_connect::lan_access::classify(request->local_endpoint().address(),
        request->remote_endpoint().address(), remote_connect::tunnel_scope());
      if (source.kind == remote_connect::source_kind_e::unknown) return std::nullopt;
      source.invite_id = remote_connect::pairing_invite_id(source);

      const auto uuid = get_client_cert_uuid_from_request(request);
      const auto digest = remote_connect::parse_lan_hex(request->certificate_sha256);
      if (uuid.empty() || !digest || !client_certificate_matches(uuid, *digest)) {
        return std::nullopt;
      }
      return remote_connect::lan_client_identity_t { uuid, *digest, std::move(source) };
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
    const bool refresh_only = request->header.count("X-EasyTier-Refresh-Only") != 0;
    bool grant_revoked = false;
    const auto result = remote_connect::complete_lan_enrollment(
      *identity, *challenge_bytes, *device_key, *proof, approval_code, &new_approval_id, refresh_only, &grant_revoked);
    if (grant_revoked) {
      write_json(response, StatusCode::gone, { { "error", "enrollment_revoked" } });
      return;
    }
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
      const std::string title = locale == "zh" ? "远程连接申请待确认" : locale == "zh_TW" ? "遠端連線申請待確認" : "Remote connection request pending";
      const std::string message = locale == "zh" ? "点击核对设备和 Moonlight 上的确认码，再决定是否允许远程连接。" :
                                  locale == "zh_TW" ? "點擊核對裝置和 Moonlight 上的確認碼，再決定是否允許遠端連線。" :
                                                      "Click to check the device and the code shown in Moonlight before allowing remote access.";
      const auto heading = name.empty() ? title : title + " · " + name;
      remote_connect::notify_lan_approval(identity->uuid, *challenge_bytes, heading, message);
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

    write_json(response, StatusCode::ok, remote_connect::enrollment_json(*result));
  }
}  // namespace nvhttp::easytier_enrollment
