/**
 * @file src/confighttp/clients.cpp
 * @brief Web UI clients handlers and routes.
 */
#define BOOST_BIND_GLOBAL_PLACEHOLDERS

#include "clients.h"
#include "client_sessions.h"
#include "pair_link.h"
#include "src/config.h"
#include "src/confighttp/auth.h"
#include "src/confighttp/common.h"
#include "src/confighttp/pairing.h"
#include "src/crypto.h"
#include "src/display_device/color_profile.h"
#include "src/hdr/client_display_capabilities.h"
#include "src/http/types.h"
#include "src/httpcommon.h"
#include "src/logging.h"
#include "src/network.h"
#include "src/nvhttp.h"
#include "src/process.h"
#include "src/public_address.h"
#include "src/remote_connect/enrollment_json.h"
#include "src/rtsp.h"
#include "src/stream.h"
#include "src/utility.h"
#include "src/webhook/webhook.h"
#include <boost/property_tree/json_parser.hpp>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <set>
#include <sstream>
#include <utility>
#ifdef _WIN32
  #include "src/platform/windows/display_device/color_profile.h"
#endif

using namespace std::literals;
using json = nlohmann::json;

namespace confighttp::clients {
  namespace pt = boost::property_tree;

  using namespace confighttp;

  namespace {
    void
    saveClients(resp_https_t response, req_https_t request) {
      if (!check_content_type(response, request, "application/json")) return;
      if (!authenticate(response, request)) return;

      print_req(request);

      nlohmann::json output {
        { "status", false },
      };

      try {
        std::stringstream body;
        body << request->content.rdbuf();
        const auto input = nlohmann::json::parse(body.str());
        if (!input.is_object()) {
          throw std::invalid_argument("clients must be a serialized JSON array");
        }
        const auto clients_it = input.find("clients");
        if (clients_it == input.end() || !clients_it->is_string()) {
          throw std::invalid_argument("clients must be a serialized JSON array");
        }

        const auto serialized_clients = clients_it->get<std::string>();
        constexpr std::size_t max_clients_config_size { 1024 * 1024 };
        if (serialized_clients.size() > max_clients_config_size) {
          throw std::invalid_argument("clients configuration is too large");
        }

        const auto clients = nlohmann::json::parse(serialized_clients);
        if (!clients.is_array()) {
          throw std::invalid_argument("clients must contain a JSON array");
        }
        if (clients.size() > 1024) {
          throw std::invalid_argument("too many client settings");
        }

        std::set<std::string> uuids;
        for (const auto &client : clients) {
          if (!client.is_object()) {
            throw std::invalid_argument("each client setting must be an object");
          }

          if (const auto uuid_it = client.find("uuid"); uuid_it != client.end()) {
            if (!uuid_it->is_string() || uuid_it->get_ref<const std::string &>().size() > 128) {
              throw std::invalid_argument("client uuid must be a string of at most 128 bytes");
            }
            const auto &uuid = uuid_it->get_ref<const std::string &>();
            if (!uuid.empty() && !uuids.insert(uuid).second) {
              throw std::invalid_argument("client uuid must be unique");
            }
          }

          if (const auto name_it = client.find("name"); name_it != client.end() &&
                                                        (!name_it->is_string() || name_it->get_ref<const std::string &>().size() > 256)) {
            throw std::invalid_argument("client name must be a string of at most 256 bytes");
          }

          if (const auto profile_it = client.find("hdrProfile"); profile_it != client.end()) {
            if (!profile_it->is_string()) {
              throw std::invalid_argument("HDR profile must be a string");
            }
            const auto &profile = profile_it->get_ref<const std::string &>();
            if (!profile.empty() && !display_device::color_profile::is_valid_profile_basename(profile)) {
              throw std::invalid_argument("HDR profile must be an installed .icc or .icm filename");
            }
          }

          const auto brightness_mode = client.value("hdrBrightnessMode", "auto");
          if (brightness_mode != "auto" && brightness_mode != "manual") {
            throw std::invalid_argument("HDR brightness mode must be auto or manual");
          }
          if (brightness_mode == "manual") {
            const auto read_brightness = [&](const char *field) -> float {
              const auto value = client.find(field);
              if (value == client.end() || !value->is_number()) {
                throw std::invalid_argument(std::string { "manual HDR brightness requires numeric " } + field);
              }
              const float number = value->get<float>();
              if (!std::isfinite(number)) {
                throw std::invalid_argument(std::string { field } + " must be finite");
              }
              return number;
            };

            const auto validated = hdr::validate_client_display_capabilities(
              read_brightness("hdrBrightnessMaxNits"),
              read_brightness("hdrBrightnessMinNits"),
              read_brightness("hdrBrightnessMaxFullFrameNits"));
            if (!validated.capabilities.reported) {
              throw std::invalid_argument(validated.fallback_reason);
            }
          }
        }

        if (!config::save_clients_config(serialized_clients)) {
          output["error"] = "failed to persist client settings";
        }
        else {
          output["status"] = true;
        }
      }
      catch (const std::exception &e) {
        BOOST_LOG(warning) << "SaveClients: "sv << e.what();
        output["error"] = e.what();
      }

      send_response(response, output);
    }

    void
    savePin(resp_https_t response, req_https_t request) {
      if (!check_content_type(response, request, "application/json")) return;
      if (!authenticate(response, request)) return;

      print_req(request);

      std::stringstream ss;
      ss << request->content.rdbuf();

      pt::ptree inputTree, outputTree;

      auto g = util::fail_guard([&]() {
        std::ostringstream data;
        pt::write_json(data, outputTree);
        response->write(data.str());
      });

      try {
        pt::read_json(ss, inputTree);
        confighttp::pairing::pin_request_t pin_request;
        pin_request.pin = inputTree.get<std::string>("pin");
        pin_request.name = inputTree.get<std::string>("name");
        if (inputTree.count("id") > 0) {
          pin_request.id = inputTree.get<std::string>("id");
        }

        const auto validation_error = confighttp::pairing::validate_pin_request(pin_request);
        if (!validation_error.empty()) {
          outputTree.put("status", false);
          outputTree.put("error", validation_error);
          return;
        }

        const auto invite = inputTree.get<std::string>("approveInvite", "");
        if (!invite.empty() && (pin_request.id.empty() || !has_local_panel_credential(request))) {
          outputTree.put("status", false);
          outputTree.put("error", "Remote pairing requires a local panel and a selected request");
          return;
        }
        const bool pin_result = pin_request.id.empty() ?
                                  nvhttp::pin(pin_request.pin, pin_request.name) :
                                  nvhttp::pin_for_pending_request(pin_request.id, pin_request.pin, pin_request.name, invite);
        outputTree.put("status", pin_result);
        if (!pin_result && !pin_request.id.empty()) {
          outputTree.put("error", "Pending pairing request not found or PIN rejected");
        }

        try {
          webhook::send_event_async(webhook::event_t {
            .type = pin_result ? webhook::event_type_t::CONFIG_PIN_SUCCESS : webhook::event_type_t::CONFIG_PIN_FAILED,
            .timestamp = webhook::get_current_timestamp(),
            .client_name = pin_request.name,
            .client_ip = net::addr_to_normalized_string(request->remote_endpoint().address()),
            .server_ip = net::addr_to_normalized_string(request->local_endpoint().address()) });
        }
        catch (...) {
          BOOST_LOG(error) << "Webhook pairing event construction failed"sv;
        }
      }
      catch (std::exception &e) {
        BOOST_LOG(warning) << "SavePin: "sv << e.what();
        outputTree.put("status", false);
        outputTree.put("error", e.what());

        try {
          webhook::send_event_async(webhook::event_t {
            .type = webhook::event_type_t::CONFIG_PIN_FAILED,
            .timestamp = webhook::get_current_timestamp(),
            .client_ip = net::addr_to_normalized_string(request->remote_endpoint().address()),
            .server_ip = net::addr_to_normalized_string(request->local_endpoint().address()),
            .extra_data = { { "error", "invalid_request" } } });
        }
        catch (...) {
          BOOST_LOG(error) << "Webhook pairing failure event construction failed"sv;
        }
        return;
      }
    }

    void
    getQrPairStatus(resp_https_t response, req_https_t request) {
      if (!authenticate(response, request)) return;

      print_req(request);

      nlohmann::json j;
      j["status"] = nvhttp::get_qr_pair_status();

      std::string content = j.dump();
      web::CaseInsensitiveMultimap headers;
      headers.emplace("Content-Type", "application/json");
      response->write(web::StatusCode::ok, content, headers);
    }

    void
    generateQrPairInfo(resp_https_t response, req_https_t request) {
      if (!authenticate(response, request)) return;

      print_req(request);

      pt::ptree outputTree;

      auto g = util::fail_guard([&]() {
        std::ostringstream data;
        pt::write_json(data, outputTree);
        response->write(data.str());
      });

      // Generate a random 4-digit PIN using OpenSSL CSPRNG
      const auto random_bytes = crypto::rand(sizeof(std::uint16_t));
      if (random_bytes.size() != sizeof(std::uint16_t)) {
        outputTree.put("status", false);
        outputTree.put("error", "Failed to generate pairing PIN");
        return;
      }
      std::uint16_t random_val;
      std::memcpy(&random_val, random_bytes.data(), sizeof(random_val));
      int pin_num = random_val % 10000;
      char pin_buf[5];
      std::snprintf(pin_buf, sizeof(pin_buf), "%04d", pin_num);
      std::string pin(pin_buf);

      // Set the preset PIN in nvhttp (valid for 120 seconds)
      std::string server_name = config::nvhttp.sunshine_name;
      if (!nvhttp::set_preset_pin(pin, server_name, 120)) {
        outputTree.put("status", false);
        outputTree.put("error", "Failed to set preset PIN");
        return;
      }

      // The link the client scans. The port is the GameStream HTTP port (the
      // configured base port), not the port of this Web UI request.
      pair_link::request_t link;
      link.socket_address = net::addr_to_normalized_string(request->local_endpoint().address());
      if (const auto host_header = request->header.find("host"); host_header != request->header.end()) {
        link.host_header = host_header->second;
      }
      link.http_port = net::map_port(nvhttp::PORT_HTTP);
      const auto endpoints = public_address::effective_endpoints(config::nvhttp.external_endpoints, config::nvhttp.external_ip);
      if (!endpoints.endpoints.empty()) {
        const auto &first = endpoints.endpoints.front();
        link.external_host = first.host;
        link.external_port = first.port;
      }
      try {
        for (const auto &address : net::local_addresses()) link.interface_addresses.push_back(address.address);
      }
      catch (const std::exception &error) {
        BOOST_LOG(warning) << "QR pair: unable to list local addresses: "sv << error.what();
      }
      link.default_route_address = pair_link::default_route_address();

      const auto target = pair_link::select_target(link);
      const auto url = pair_link::pair_url(target, pin, server_name);
      if (url.empty()) {
        nvhttp::clear_preset_pin();
        outputTree.put("status", false);
        outputTree.put("error", "No reachable address for the pairing link");
        BOOST_LOG(warning) << "QR pair: no reachable address (socket "sv << link.socket_address << ")"sv;
        return;
      }

      BOOST_LOG(info) << "QR pair: host "sv << target.host << " port "sv << target.port;
      outputTree.put("status", true);
      outputTree.put("pin", pin);
      outputTree.put("host", target.host);
      outputTree.put("port", target.port);
      outputTree.put("name", server_name);
      outputTree.put("url", url);
      outputTree.put("expires_in", 120);
    }

    void
    cancelQrPair(resp_https_t response, req_https_t request) {
      if (!authenticate(response, request)) return;

      print_req(request);

      nvhttp::clear_preset_pin();

      pt::ptree outputTree;
      outputTree.put("status", true);

      std::ostringstream data;
      pt::write_json(data, outputTree);
      response->write(data.str());
    }

    void
    unpairAll(resp_https_t response, req_https_t request) {
      if (!authenticate(response, request)) return;

      print_req(request);

      pt::ptree outputTree;

      auto g = util::fail_guard([&]() {
        std::ostringstream data;
        pt::write_json(data, outputTree);
        response->write(data.str());
      });
      std::lock_guard pairing_lock(remote_connect::paired_enrollment_mutex());
      if (!remote_connect::revoke_all_lan_pairings()) {
        outputTree.put("status", false);
        outputTree.put("error", "Could not revoke remote access for paired devices");
        return;
      }

      const auto clients = nvhttp::get_all_clients();
      if (!nvhttp::erase_all_clients()) {
        outputTree.put("status", false);
        outputTree.put("remote_revoked", true);
        outputTree.put("error", "Remote access was revoked, but paired clients could not be removed");
        return;
      }
      terminate_sessions_of_all(clients, [](const std::string &uuid) {
        rtsp_stream::terminate_client_sessions(uuid);
      });
      proc::proc.terminate();
      outputTree.put("status", true);
    }

    void
    unpair(resp_https_t response, req_https_t request) {
      if (!check_content_type(response, request, "application/json")) return;
      if (!authenticate(response, request)) return;

      print_req(request);

      std::stringstream ss;
      ss << request->content.rdbuf();

      pt::ptree inputTree, outputTree;

      auto g = util::fail_guard([&]() {
        std::ostringstream data;
        pt::write_json(data, outputTree);
        response->write(data.str());
      });

      try {
        pt::read_json(ss, inputTree);
        std::string uuid = inputTree.get<std::string>("uuid");

        // Validate UUID format (hex + hyphens, reasonable length)
        if (uuid.empty() || uuid.size() > 64) {
          outputTree.put("status", false);
          outputTree.put("error", "Invalid client UUID");
          return;
        }

        std::lock_guard pairing_lock(remote_connect::paired_enrollment_mutex());
        if (!remote_connect::revoke_lan_pairing(uuid)) {
          outputTree.put("status", false);
          outputTree.put("error", "Could not revoke remote access for this device");
          return;
        }

        const int result = nvhttp::unpair_client(uuid);
        const bool removed = result == 1;
        outputTree.put("status", removed);
        if (result < 0) {
          outputTree.put("error", "Client state could not be saved; the client stays paired");
        }
        if (removed) rtsp_stream::terminate_client_sessions(uuid);

        if (removed && nvhttp::get_all_clients().empty()) {
          proc::proc.terminate();
        }
      }
      catch (std::exception &e) {
        BOOST_LOG(warning) << "Unpair: "sv << e.what();
        outputTree.put("status", false);
        outputTree.put("error", e.what());
        return;
      }
    }

    void
    updateClient(resp_https_t response, req_https_t request) {
      if (!check_content_type(response, request, "application/json")) return;
      if (!authenticate(response, request)) return;
      json output { { "status", false } };
      try {
        const auto input = json::parse(request->content.string());
        if (!input.is_object() || !input.contains("uuid") || !input["uuid"].is_string() ||
            !input.contains("enabled") || !input["enabled"].is_boolean()) {
          throw std::invalid_argument("uuid and a boolean enabled value are required");
        }
        const auto uuid = input["uuid"].get<std::string>();
        if (uuid.empty() || uuid.size() > 64) throw std::invalid_argument("Invalid client UUID");
        const bool enabled = input["enabled"].get<bool>();
        std::lock_guard pairing_lock(remote_connect::paired_enrollment_mutex());
        const auto result = remote_connect::set_lan_pairing_enabled(uuid, enabled);
        switch (result) {
          case remote_connect::pairing_update_e::close_failed:
            output["error"] = "Could not close remote access for this device";
            break;
          case remote_connect::pairing_update_e::update_failed:
            output["error"] = "Client not found or permission could not be saved";
            break;
          case remote_connect::pairing_update_e::restore_failed:
          case remote_connect::pairing_update_e::success:
            if (!enabled) rtsp_stream::terminate_client_sessions(uuid);
            output["enabled"] = enabled;
            output["permission_saved"] = true;
            output["status"] = result == remote_connect::pairing_update_e::success;
            if (result == remote_connect::pairing_update_e::restore_failed) {
              output["error"] = "Client permission was saved, but remote access could not restart. Restart Sunshine to restore remote access.";
            }
            break;
        }
      }
      catch (const std::exception &error) {
        output["error"] = error.what();
      }
      send_response(response, output);
    }

    void
    revokeRemoteAccess(resp_https_t response, req_https_t request) {
      if (!check_content_type(response, request, "application/json")) return;
      if (!authenticate(response, request)) return;
      const auto body = request->content.string();
      const auto input = body.size() <= 4096 ? json::parse(body, nullptr, false) : json();
      const auto uuid = input.is_object() && input.size() == 1 && input.contains("uuid") && input["uuid"].is_string()
                          ? input["uuid"].get<std::string>()
                          : std::string {};
      if (uuid.empty() || uuid.size() > 64) {
        write_json(response, web::StatusCode::bad_request, { { "status", false }, { "code", "invalid_request" } });
        return;
      }
      const bool removed = remote_connect::revoke_device_access(uuid);
      send_response(response, json { { "status", removed }, { "code", removed ? "" : "revoke_failed" } });
    }

    void
    updateRemoteAccess(resp_https_t response, req_https_t request) {
      if (!check_content_type(response, request, "application/json")) return;
      if (!authenticate(response, request)) return;
      const auto body = request->content.string();
      const auto input = body.size() <= 4096 ? json::parse(body, nullptr, false) : json();
      if (!input.is_object() || input.size() != 2 || !input.contains("uuid") || !input["uuid"].is_string() ||
          !input.contains("enabled") || !input["enabled"].is_boolean()) {
        write_json(response, web::StatusCode::bad_request, { { "status", false }, { "code", "invalid_request" } });
        return;
      }
      const auto uuid = input["uuid"].get<std::string>();
      if (uuid.empty() || uuid.size() > 64) {
        write_json(response, web::StatusCode::bad_request, { { "status", false }, { "code", "invalid_request" } });
        return;
      }

      using enum remote_connect::settings_result_e;
      const bool enabled = input["enabled"].get<bool>();
      const auto result = remote_connect::set_device_enabled(uuid, enabled);
      const auto state = remote_connect::status();
      const bool saved = result == applied || result == retry_pending || result == credentials_required;
      const auto access = std::find_if(state.devices.begin(), state.devices.end(), [&](const auto &device) { return device.uuid == uuid; });
      send_response(response, json {
                                { "status", result == applied },
                                { "saved", saved },
                                { "enabled", access != state.devices.end() && access->enabled },
                                { "hostEnabled", state.enabled },
                                { "running", state.running },
                                { "applyPending", state.apply_pending },
                                { "runtimeStateKnown", state.runtime_state_known },
                                { "code", result == credentials_required ? "credentials_required" :
                                          result == invalid              ? "invalid_device_or_settings" :
                                          result == unavailable          ? "service_unavailable" :
                                          result == retry_pending        ? "retry_pending" :
                                                                           "" },
                              });
    }

    void
    renameClient(resp_https_t response, req_https_t request) {
      if (!check_content_type(response, request, "application/json")) return;
      if (!authenticate(response, request)) return;

      print_req(request);

      pt::ptree inputTree, outputTree;

      auto g = util::fail_guard([&]() {
        std::ostringstream data;
        pt::write_json(data, outputTree);
        response->write(data.str());
      });

      try {
        std::stringstream ss;
        ss << request->content.rdbuf();
        pt::read_json(ss, inputTree);

        std::string uuid = inputTree.get<std::string>("uuid");
        std::string new_name = inputTree.get<std::string>("name");

        if (new_name.empty()) {
          outputTree.put("status", false);
          outputTree.put("error", "Name cannot be empty");
          return;
        }

        bool result = nvhttp::rename_client(uuid, new_name);
        outputTree.put("status", result);
        if (!result) {
          outputTree.put("error", "Client not found");
        }
      }
      catch (std::exception &e) {
        BOOST_LOG(warning) << "Rename client: "sv << e.what();
        outputTree.put("status", false);
        outputTree.put("error", e.what());
      }
    }

    void
    pairingInvite(resp_https_t response, req_https_t request) {
      if (!check_content_type(response, request, "application/json") || !authenticate(response, request) ||
          !require_local_panel_credential(response, request, "managing remote pairing invitations")) {
        return;
      }
      const auto body = request->content.string();
      const auto input = body.size() <= 256 ? json::parse(body, nullptr, false) : json();
      if (request->path == "/api/remote-connect/invite/cancel") {
        const bool valid = input.is_object() && input.size() == 1 && input.contains("id") && input["id"].is_string() &&
                           remote_connect::parse_lan_hex(input["id"].get_ref<const std::string &>()).has_value();
        write_json(response, web::StatusCode::ok, { { "status", valid && remote_connect::cancel_pairing_invite(input["id"].get<std::string>()) } });
        return;
      }
      if (!input.is_object() || !input.empty() || http::unique_id.empty()) {
        write_json_error(response, web::StatusCode::bad_request, "Invalid pairing request");
        return;
      }
      const auto invite = remote_connect::issue_pairing_invite();
      if (!invite) {
        write_json_error(response, web::StatusCode::service_unavailable, "Remote pairing unavailable");
        return;
      }
      const json envelope {
        { "host_uuid", http::unique_id },
        { "expires_at", invite->expires_at },
        { "config", remote_connect::enrollment_json(invite->config) },
      };
      const auto encoded = web::encode_base64url(envelope.dump());
      write_json(response, web::StatusCode::ok, {
        { "status", true },
        { "id", invite->config.client_public_key },
        { "expires_at", invite->expires_at },
        { "link", "moonlight://remote-connect#" + encoded },
      });
    }

    void
    manageRemoteEnrollment(resp_https_t response, req_https_t request) {
      if (!check_content_type(response, request, "application/json")) return;
      if (!authenticate(response, request)) return;
      if (!require_local_panel_credential(response, request, "managing remote enrollment approval")) return;

      const auto body = request->content.string();
      const auto input = body.size() <= 4096 ? json::parse(body, nullptr, false) : json();
      bool success = false;
      if (input.is_object() && input.size() == 2 && input.contains("uuid") && input["uuid"].is_string() &&
          input.contains("request_id") && input["request_id"].is_string()) {
        const auto &uuid = input["uuid"].get_ref<const std::string &>();
        const auto id = remote_connect::parse_lan_hex(input["request_id"].get_ref<const std::string &>());
        if (!uuid.empty() && uuid.size() <= 64 && id) {
          success = request->path == "/api/clients/undo-remote-enrollment"
                      ? remote_connect::undo_lan_enrollment(uuid, *id)
                      : remote_connect::approve_lan_enrollment(uuid, *id);
        }
      }
      send_response(response, json { { "status", success } });
    }

    void
    listClients(resp_https_t response, req_https_t request) {
      if (!authenticate(response, request)) return;

      print_req(request);
      nlohmann::json named_certs = nvhttp::get_all_clients();
      const auto sessions = stream::session::get_all_sessions_info();
      const auto remote_status = remote_connect::status();
      const bool panel = has_local_panel_credential(request);
      for (auto &client : named_certs) {
        if (!client.is_object()) continue;
        const auto uuid = client.value("uuid", std::string {});
        const auto name = client.value("name", std::string {});
        client["streaming"] = false;
        if (const auto access = std::find_if(remote_status.devices.begin(), remote_status.devices.end(), [&](const auto &device) {
              return device.uuid == uuid;
            });
          access != remote_status.devices.end()) {
          client["remoteAccess"] = { { "enabled", access->enabled }, { "pending", remote_status.apply_pending } };
        }
        const auto enrollment_info = [&](const auto &request_id, const auto &source) {
          const auto id = remote_connect::format_lan_hex(request_id);
          json info {
            { "requestId", id }, { "code", id.substr(0, 8) },
            { "source", pairing::connection_source_json(source, panel) },
          };
          if (panel && !source.invite_id.empty()) info["inviteId"] = source.invite_id;
          return info;
        };
        if (const auto pending = remote_connect::pending_lan_approval(uuid)) {
          client["remoteEnrollment"] = enrollment_info(pending->request_id, pending->identity.source);
        } else if (panel) {
          if (const auto recent = remote_connect::recent_lan_approval(uuid)) {
            client["recentRemoteApproval"] = enrollment_info(recent->request_id, recent->source);
            if (!recent->pairing_id.empty()) client["recentRemoteApproval"]["pairingId"] = recent->pairing_id;
          }
        }
        const auto session = std::find_if(sessions.begin(), sessions.end(), [&](const auto &candidate) {
          return (!uuid.empty() && candidate.client_uuid == uuid) ||
                 (uuid.empty() && !name.empty() && candidate.client_name == name);
        });
        if (session == sessions.end()) continue;

        client["streaming"] = true;

        client["hdrBrightnessRuntime"] = {
          { "active", true },
          { "reported", session->hdr_brightness_reported },
          { "source", session->hdr_brightness_source },
          { "maxNits", session->hdr_max_nits },
          { "minNits", session->hdr_min_nits },
          { "maxFullFrameNits", session->hdr_max_full_frame_nits },
        };
      }
      nlohmann::json output_tree;
      output_tree["named_certs"] = named_certs;
      output_tree["remoteConnect"] = {
        { "canApproveEnrollment", panel },
        { "enabled", remote_status.enabled },
        { "running", remote_status.running },
        { "applyPending", remote_status.apply_pending },
        { "runtimeStateKnown", remote_status.runtime_state_known },
        { "grantsKnown", remote_status.grants_known },
        { "runtimeAvailable", remote_status.runtime_available },
        { "credentialsConfigured", remote_status.credentials_configured },
        { "peerOverridden", remote_status.peer_overridden },
        { "enabledOverridden", remote_status.enabled_overridden },
        { "customPeer", remote_status.custom_peer },
        { "customPeers", remote_status.custom_peers },
        { "savedPeers", remote_status.saved_peers },
        { "peerNames", remote_status.peer_names },
      };
      if (panel && (remote_status.runtime_state_known || !remote_status.active_invite_id.empty())) {
        output_tree["remoteConnect"]["activeInviteId"] = remote_status.active_invite_id;
      }
      output_tree["status"] = "true";
      send_response(response, output_tree);
    }

    void
    listColorProfiles(resp_https_t response, req_https_t request) {
      if (!authenticate(response, request)) return;

#ifdef _WIN32
      const auto windows_directory = []() -> std::filesystem::path {
        if (const char *windir = std::getenv("WINDIR"); windir && *windir) {
          return windir;
        }
        return R"(C:\Windows)";
      }();
      const auto color_directory = windows_directory / "System32" / "spool" / "drivers" / "color";

      std::error_code error;
      std::vector<std::string> profiles;
      std::filesystem::directory_iterator entry { color_directory, std::filesystem::directory_options::skip_permission_denied, error };
      const std::filesystem::directory_iterator end;
      while (!error && entry != end) {
        std::error_code entry_error;
        if (entry->is_regular_file(entry_error) && !entry_error) {
          const auto utf8_name = entry->path().filename().u8string();
          const std::string profile_name {
            reinterpret_cast<const char *>(utf8_name.data()),
            utf8_name.size()
          };
          if (display_device::color_profile::is_valid_profile_basename(profile_name)) {
            profiles.push_back(profile_name);
          }
        }
        entry.increment(error);
      }

      if (error) {
        send_response(response, nlohmann::json {
                                  { "status", false },
                                  { "supported", true },
                                  { "profiles", nlohmann::json::array() },
                                  { "error", "failed to enumerate installed color profiles" },
                                });
        return;
      }

      std::sort(profiles.begin(), profiles.end());
      send_response(response, nlohmann::json {
                                { "status", true },
                                { "supported", true },
                                { "profiles", profiles },
                              });
#else
      send_response(response, nlohmann::json {
                                { "status", true },
                                { "supported", false },
                                { "profiles", nlohmann::json::array() },
                              });
#endif
    }

  }  // namespace

  void
  register_routes(https_server_t &server) {
    server.resource["^/api/pin$"]["POST"] = savePin;
    server.resource["^/api/pairing/pin$"]["POST"] = savePin;
    server.resource["^/api/qr-pair$"]["POST"] = generateQrPairInfo;
    server.resource["^/api/qr-pair/cancel$"]["POST"] = cancelQrPair;
    server.resource["^/api/qr-pair$"]["GET"] = getQrPairStatus;
    server.resource["^/api/clients/unpair-all$"]["POST"] = unpairAll;
    server.resource["^/api/clients/list$"]["GET"] = listClients;
    server.resource["^/api/clients/list$"]["POST"] = saveClients;
    server.resource["^/api/color-profiles$"]["GET"] = listColorProfiles;
    server.resource["^/api/clients/unpair$"]["POST"] = unpair;
    server.resource["^/api/clients/rename$"]["POST"] = renameClient;
    server.resource["^/api/clients/update$"]["POST"] = updateClient;
    server.resource["^/api/clients/remote-access$"]["POST"] = updateRemoteAccess;
    server.resource["^/api/clients/revoke-remote-access$"]["POST"] = revokeRemoteAccess;
    server.resource["^/api/remote-connect/invite$"]["POST"] = pairingInvite;
    server.resource["^/api/remote-connect/invite/cancel$"]["POST"] = pairingInvite;
    server.resource["^/api/clients/approve-remote-enrollment$"]["POST"] = manageRemoteEnrollment;
    server.resource["^/api/clients/undo-remote-enrollment$"]["POST"] = manageRemoteEnrollment;
  }

}  // namespace confighttp::clients
