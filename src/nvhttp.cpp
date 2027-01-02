/**
 * @file src/nvhttp.cpp
 * @brief Definitions for the nvhttp (GameStream) server.
 */
// macros
#define BOOST_BIND_GLOBAL_PLACEHOLDERS

// standard includes
#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

// lib includes
#include "src/http/server.h"
#include "src/log_text.h"
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/context_base.hpp>
#include <boost/atomic.hpp>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/xml_parser.hpp>
#include <nlohmann/json.hpp>
#include <openssl/ssl.h>

// local includes
#include "ai/http_stream.h"
#include "ai/proxy.h"
#include "build_info.h"
#include "client_fingerprint.h"
#include "client_interface.h"
#include "config.h"
#include "confighttp.h"
#include "display_device/parsed_config.h"
#include "display_device/session.h"
#include "display_device/vdd_capability.h"
#include "file_handler.h"
#include "file_mapping/file_mapping_http.h"
#include "file_mapping/service.h"
#include "file_transfer/file_transfer_http.h"
#include "file_transfer/file_drop.h"
#include "globals.h"
#include "hdr/session_target.h"
#include "http_util.h"
#include "httpcommon.h"
#include "image_enhancement/nr_defaults.h"
#include "launch_splash/launch_splash.h"
#include "logging.h"
#include "network.h"
#include "network_reachability.h"
#include "nvhttp.h"
#include "nvhttp/abr_api.h"
#include "nvhttp/ai_api.h"
#include "nvhttp/apps.h"
#include "nvhttp/clipboard_api.h"
#include "nvhttp/display_control.h"
#include "nvhttp/display_scale.h"
#include "nvhttp/dynamic_params.h"
#include "nvhttp/easytier_enrollment.h"
#include "nvhttp/idle_resume.h"
#include "nvhttp/network_probe.h"
#include "nvhttp/pairing.h"
#include "nvhttp/sessions.h"
#include "nvhttp_stream_start.h"
#include "platform/common.h"
#include "remote_connect/service.h"
#include "platform/run_command.h"
#include "process.h"
#include "remote_usb/reverse_tunnel_service.h"
#include "rtsp.h"
#include "startup_gate.h"
#include "stream.h"
#include "touch_keyboard_session.h"
#include "tray/system_tray.h"
#include "utility.h"
#include "uuid.h"
#include "video.h"
#include "webhook/webhook.h"
#ifdef _WIN32
  #include "usb_stream_tunnel.h"
#endif

using json = nlohmann::json;

using namespace std::literals;
namespace nvhttp {

  static constexpr std::string_view EMPTY_PROPERTY_TREE_ERROR_MSG = "Property tree is empty. Probably, control flow got interrupted by an unexpected C++ exception. This is a bug in Sunshine. Moonlight-qt will report Malformed XML (missing root element)."sv;

  namespace pt = boost::property_tree;

  static const std::unordered_set<std::string> blocked_paths = {
    "/", "/index.html", "/index.htm", "/index",
    "/favicon.ico", "/favicon.png", "/favicon.svg"
  };

  boost::atomic<uint32_t> session_id_counter { 0 };
  using https_server_t = web::Server<SunshineHTTPS>;
  using http_server_t = web::Server<web::HTTP>;

  using args_t = web::CaseInsensitiveMultimap;
  // Both HTTPS handlers can run on different workers. Publish the first ticket
  // before another request decides whether it may change the host's topology.
  static std::mutex stream_start_mutex;
  using resp_https_t = std::shared_ptr<typename web::ServerBase<SunshineHTTPS>::Response>;
  using req_https_t = std::shared_ptr<typename web::ServerBase<SunshineHTTPS>::Request>;
  using resp_http_t = std::shared_ptr<typename web::ServerBase<web::HTTP>::Response>;
  using req_http_t = std::shared_ptr<typename web::ServerBase<web::HTTP>::Request>;

  // Get the client certificate UUID authenticated on this request's TLS connection.
  std::string
  get_client_cert_uuid_from_request(req_https_t request) {
    return request ? request->client_uuid : std::string {};
  }

  std::string
  get_arg(const args_t &args, const char *name, const char *default_value = nullptr) {
    auto it = args.find(name);
    if (it == std::end(args)) {
      if (default_value != NULL) {
        return std::string(default_value);
      }

      throw std::out_of_range(name);
    }
    return it->second;
  }

  std::optional<std::string_view>
  find_arg(const args_t &args, const char *name) {
    const auto it = args.find(name);
    return it == args.end() ? std::nullopt : std::make_optional<std::string_view>(it->second);
  }

  client_family::observation_t
  make_family_observation(const args_t &args, const args_t &headers) {
    client_family::observation_t observation;
    observation.now = client_family::unix_now();
    for (const auto &[name, value] : headers) {
      client_family::add_header(observation, name, value);
    }
    for (const auto &[name, value] : args) {
      client_family::add_query(observation, name, value);
    }
    return observation;
  }

  // VoidLink is the phone and tablet client: when the request does not say whether the client is a touch device,
  // this family answers for Sparxie's automatic Endfield input (SUNSHINE_CLIENT_TOUCH).
  bool
  request_is_touch_family(const args_t &args, const args_t &headers) {
    return client_family::identify(make_family_observation(args, headers)).family == client_family::family_e::voidlink;
  }

  // /launch and /resume carry no device name in the standard exchange, so a session that came without one takes the
  // name stored with the paired certificate that authenticated it.
  void
  resolve_session_client_name(rtsp_stream::launch_session_t &session) {
    if (session.client_cert_uuid.empty()) {
      return;
    }
    const auto paired = find_paired_client(session.client_cert_uuid);
    session.client_name = client_family::session_client_name(session.client_name, paired ? std::string_view { paired->name } : std::string_view {});
  }

#ifdef _WIN32
  bool
  bind_direct_usb_video(const req_https_t &request, rtsp_stream::launch_session_t &session, pt::ptree &tree) {
    if (!config::nvhttp.usb_wired_streaming_enabled) return true;
    const auto [first, last] = request->header.equal_range(std::string(usb_stream_tunnel::video_launch_header));
    if (first == last) return true;

    if (session.client_cert_uuid.empty() || !is_client_enabled(session.client_cert_uuid)) {
      tree.put("root.<xmlattr>.status_code", 403);
      tree.put("root.<xmlattr>.status_message", "Direct USB video requires an enabled paired client");
      return false;
    }
    if (std::next(first) == last) session.direct_usb_video = usb_stream_tunnel::claim_video(first->second);
    if (!session.direct_usb_video) {
      tree.put("root.<xmlattr>.status_code", 400);
      tree.put("root.<xmlattr>.status_message", "Direct USB video token is invalid or expired");
      return false;
    }
    return true;
  }
#endif

#ifdef _WIN32
  int
  prepare_touch_keyboard(rtsp_stream::launch_session_t &session) {
    int intent = session.touch_keyboard;
    if (intent < 0 && config::get_client_touch_keyboard_enabled(session.client_cert_uuid)) {
      intent = 1;
    }
    const bool touch_client = intent == 1 || (session.touch_keyboard < 0 && session.touch_family);
    session.env["SUNSHINE_CLIENT_TOUCH"] = touch_client ? "true" : "false";
    return intent;
  }
#endif

  std::optional<display_device::physical_screen_mode_e>
  read_physical_screen_mode(const args_t &args, pt::ptree &tree, const char *result_node) {
    auto mode = display_device::parse_physical_screen_mode(args);
#ifndef _WIN32
    if (mode != display_device::physical_screen_mode_e::follow_host) mode.reset();
#endif
    if (!mode) {
      tree.put(result_node, 0);
      tree.put("root.<xmlattr>.status_code", 400);
      tree.put("root.<xmlattr>.status_message", "Unsupported or ambiguous physicalScreenMode");
    }
    return mode;
  }

  std::shared_ptr<rtsp_stream::launch_session_t>
  make_launch_session(bool host_audio, const args_t &args, display_device::physical_screen_mode_e physical_screen_mode, const proc::ctx_t *starting_app) {
    auto launch_session = std::make_shared<rtsp_stream::launch_session_t>();

    launch_session->id = ++session_id_counter;

    auto rikey = util::from_hex_vec(get_arg(args, "rikey"), true);
    std::copy(rikey.cbegin(), rikey.cend(), std::back_inserter(launch_session->gcm_key));

    launch_session->host_audio = host_audio;
    std::stringstream mode = std::stringstream(get_arg(args, "mode", "0x0x0"));
    // Split mode by the char "x", to populate width/height/fps
    int x = 0;
    std::string segment;
    while (std::getline(mode, segment, 'x')) {
      if (x == 0) launch_session->width = atoi(segment.c_str());
      if (x == 1) launch_session->height = atoi(segment.c_str());
      if (x == 2) launch_session->fps = atoi(segment.c_str());
      x++;
    }
    launch_session->unique_id = (get_arg(args, "uniqueid", "unknown"));
    launch_session->client_name = (get_arg(args, "clientname", "unknown"));
    launch_session->appid = util::from_view(get_arg(args, "appid", "unknown"));
    launch_session->enable_sops = util::from_view(get_arg(args, "sops", "0"));
    launch_session->surround_info = util::from_view(get_arg(args, "surroundAudioInfo", "196610"));
    launch_session->surround_params = (get_arg(args, "surroundParams", ""));
    launch_session->continuous_audio = util::from_view(get_arg(args, "continuousAudio", "0"));
    launch_session->gcmap = util::from_view(get_arg(args, "gcmap", "0"));
    launch_session->enable_hdr = util::from_view(get_arg(args, "hdrMode", "0"));
    if (launch_session->enable_hdr) {
      const auto app_rtx_hdr = starting_app ? starting_app->rtx_hdr : proc::proc.get_app_rtx_hdr_config(launch_session->appid);
      if (app_rtx_hdr && app_rtx_hdr->enabled) {
        launch_session->hdr_backend = image_enhancement::manager().acquire_selected(image_enhancement::backend_capability_e::hdr);
        if (launch_session->hdr_backend && launch_session->hdr_backend->id == image_enhancement::NVIDIA_RTX_VIDEO_BACKEND) {
          launch_session->synthetic_hdr = *app_rtx_hdr;
        }
      }
    }
    if (const auto defaults = image_enhancement::load_nr_defaults()) {
      const auto &f = defaults->filter;
      launch_session->dlssnr_params.intensity = f.nr_intensity;
      launch_session->dlssnr_params.style = f.nr_style;
      launch_session->dlssnr_params.skin_structure_strength = f.nr_skin_structure_strength;
      launch_session->dlssnr_params.auto_mask = f.nr_auto_mask;
      launch_session->dlssnr_params.ui_correction = f.nr_ui_correction;
      launch_session->dlssnr_params.motion_quality = f.nr_motion_quality;
      launch_session->dlssnr_scale_percent = f.nr_scale_percent;
    }
    const auto app_nr = starting_app ? starting_app->dlssnr : proc::proc.get_app_dlssnr_config(launch_session->appid);
    if (app_nr) launch_session->dlssnr_params = *app_nr;
    // App Off opts out. Both Auto and On require the global switch, including on resume.
    launch_session->dlssnr_params.enabled = !app_nr || app_nr->enabled;
    if (launch_session->dlssnr_params.enabled) {
      launch_session->dlssnr_backend = image_enhancement::manager().acquire_selected(image_enhancement::backend_capability_e::nr);
    }
    launch_session->use_vdd = util::from_view(get_arg(args, "useVdd", "0"));
    launch_session->custom_screen_mode = util::from_view(get_arg(args, "customScreenMode", "-1"));
    launch_session->physical_screen_mode = physical_screen_mode;
#ifdef _WIN32
    if (physical_screen_mode == display_device::physical_screen_mode_e::off) {
      launch_session->use_vdd = true;
      launch_session->custom_screen_mode = static_cast<int>(display_device::parsed_config_t::device_prep_e::ensure_only_display);
    }
#endif
    // Client-declared touch-keyboard intent (Sunshine protocol extension).
    // -1 undeclared: fall back to the per-client server profile; 0 and 1
    // request that the GUI suppress or enable auto-invoke for the session.
    launch_session->touch_keyboard = util::from_view(get_arg(args, "touchKeyboard", "-1"));
    // Client-declared controller emulation type (Sunshine protocol extension
    // carried on the /launch and /resume query string). Values outside the
    // host vocabulary are ignored with a warning and treated as undeclared.
    {
      auto declared_gamepad = get_arg(args, "gamepad", "");
      if (!declared_gamepad.empty() &&
          declared_gamepad != "auto"sv && declared_gamepad != "x360"sv &&
          declared_gamepad != "ds4"sv && declared_gamepad != "ds5"sv) {
        BOOST_LOG(warning) << "Ignoring unknown client gamepad preference: "sv << declared_gamepad;
        declared_gamepad.clear();
      }
      launch_session->client_gamepad = declared_gamepad;
      if (!declared_gamepad.empty()) {
        BOOST_LOG(info) << "Client declared gamepad preference: "sv << declared_gamepad;
      }
    }
    const auto hdr_capabilities = hdr::parse_client_display_capabilities(
      find_arg(args, "maxBrightness"),
      find_arg(args, "minBrightness"),
      find_arg(args, "maxAverageBrightness"));
    launch_session->reported_hdr_capabilities = hdr_capabilities.capabilities;
    launch_session->hdr_capabilities = hdr_capabilities.capabilities;
    launch_session->hdr_target_source = hdr_capabilities.capabilities.reported ?
                                          hdr::target_source_e::client_report :
                                          hdr::target_source_e::safe_defaults;
    if (!hdr_capabilities.fallback_reason.empty()) {
      BOOST_LOG(warning) << hdr_capabilities.fallback_reason << "; using safe HDR luminance defaults";
    }

    // Get display_name from query parameter if provided
    std::string display_name = get_arg(args, "display_name", "");
#ifdef _WIN32
    if (physical_screen_mode == display_device::physical_screen_mode_e::off) display_name = VDD_NAME;
#endif
    if (!display_name.empty()) {
      launch_session->env["SUNSHINE_CLIENT_DISPLAY_NAME"] = display_name;
      BOOST_LOG(info) << "Launch session will use specified display: " << display_name;
    }

    // Encrypted RTSP is enabled with client reported corever >= 1
    auto corever = util::from_view(get_arg(args, "corever", "0"));
    if (corever >= 1) {
      launch_session->rtsp_cipher = crypto::cipher::gcm_t {
        launch_session->gcm_key, false
      };
      launch_session->rtsp_iv_counter = 0;
    }
    launch_session->rtsp_url_scheme = launch_session->rtsp_cipher ? "rtspenc://"s : "rtsp://"s;

    // Generate the unique identifiers for this connection that we will send later during RTSP handshake
    const auto random_data = crypto::rand(8 + sizeof(launch_session->control_connect_data));
    if (random_data.size() != 8 + sizeof(launch_session->control_connect_data)) {
      BOOST_LOG(error) << "Failed to generate launch session random data"sv;
      return {};
    }
    launch_session->av_ping_payload = util::hex_vec(random_data.substr(0, 8));
    std::memcpy(
      &launch_session->control_connect_data,
      random_data.data() + 8,
      sizeof(launch_session->control_connect_data));

    launch_session->iv.resize(16);
    uint32_t prepend_iv = util::endian::big<uint32_t>(util::from_view(get_arg(args, "rikeyid")));
    auto prepend_iv_p = (uint8_t *) &prepend_iv;
    std::copy(prepend_iv_p, prepend_iv_p + sizeof(prepend_iv), std::begin(launch_session->iv));

    // set auto enable sops
    launch_session->enable_sops = "1";

    launch_session->env["SUNSHINE_CLIENT_ID"] = std::to_string(launch_session->id);
    launch_session->env["SUNSHINE_CLIENT_UNIQUE_ID"] = launch_session->unique_id;
    launch_session->env["SUNSHINE_CLIENT_NAME"] = launch_session->client_name;
    launch_session->env["SUNSHINE_CLIENT_WIDTH"] = std::to_string(launch_session->width);
    launch_session->env["SUNSHINE_CLIENT_HEIGHT"] = std::to_string(launch_session->height);
    launch_session->env["SUNSHINE_CLIENT_FPS"] = std::to_string(launch_session->fps);
    launch_session->env["SUNSHINE_CLIENT_HDR"] = launch_session->enable_hdr ? "true" : "false";
    launch_session->sync_hdr_environment();
    launch_session->env["SUNSHINE_CLIENT_GCMAP"] = std::to_string(launch_session->gcmap);
    launch_session->env["SUNSHINE_CLIENT_HOST_AUDIO"] = launch_session->host_audio ? "true" : "false";
    launch_session->env["SUNSHINE_CLIENT_ENABLE_SOPS"] = launch_session->enable_sops ? "true" : "false";
    launch_session->env["SUNSHINE_CLIENT_ENABLE_MIC"] = launch_session->enable_mic ? "true" : "false";
    launch_session->env["SUNSHINE_CLIENT_USE_VDD"] = launch_session->use_vdd ? "true" : "false";
    launch_session->env["SUNSHINE_CLIENT_CUSTOM_SCREEN_MODE"] = std::to_string(launch_session->custom_screen_mode);
    int channelCount = launch_session->surround_info & (65535);
    switch (channelCount) {
      case 2:
        launch_session->env["SUNSHINE_CLIENT_AUDIO_CONFIGURATION"] = "2.0";
        break;
      case 6:
        launch_session->env["SUNSHINE_CLIENT_AUDIO_CONFIGURATION"] = "5.1";
        break;
      case 8:
        launch_session->env["SUNSHINE_CLIENT_AUDIO_CONFIGURATION"] = "7.1";
        break;
      case 12:
        launch_session->env["SUNSHINE_CLIENT_AUDIO_CONFIGURATION"] = "7.1.4";
        break;
    }

    return launch_session;
  }

  bool
  bind_physical_screen(pt::ptree &tree, rtsp_stream::launch_session_t &launch_session, std::string_view result_node) {
#ifdef _WIN32
    if (!display_device::session_t::get().bind_privacy_screen(launch_session)) {
      tree.put("root.<xmlattr>.status_code", 409);
      tree.put("root.<xmlattr>.status_message", "The current stream cannot share the requested physical screen mode. Disconnect it before changing modes.");
      tree.put(std::string { "root." } + std::string { result_node }, 0);
      return false;
    }
#endif
    return true;
  }

  void
  resume_conflict(pt::ptree &tree, const char *message) {
    tree.put("root.resume", 0);
    tree.put("root.<xmlattr>.status_code", 409);
    tree.put("root.<xmlattr>.status_message", message);
  }

  bool
  register_launch_ticket(pt::ptree &tree,
    const std::shared_ptr<rtsp_stream::launch_session_t> &launch_session,
    std::string_view result_node) {
    if (!bind_physical_screen(tree, *launch_session, result_node)) return false;
    auto lifecycle = proc::proc.lock_resume_instance(*launch_session);
    if (const auto error = lifecycle.error()) {
      resume_conflict(tree, error);
      return false;
    }
    const auto result = rtsp_stream::launch_session_raise(launch_session);
    if (result == rtsp_stream::launch_ticket_register_e::denied) {
      tree.put("root.<xmlattr>.status_code", 403);
      tree.put("root.<xmlattr>.status_message", "Client disabled or unpaired");
      tree.put(std::string { "root." } + std::string { result_node }, 0);
      return false;
    }
    if (result == rtsp_stream::launch_ticket_register_e::accepted ||
        result == rtsp_stream::launch_ticket_register_e::replaced) {
      return true;
    }

    const auto busy = result == rtsp_stream::launch_ticket_register_e::client_busy;
    tree.put("root.<xmlattr>.status_code", busy ? 409 : 503);
    tree.put("root.<xmlattr>.status_message",
      busy ? "A streaming handshake is already in progress for this client" :
             "The host has no capacity for another pending streaming handshake");
    tree.put(std::string { "root." } + std::string { result_node }, 0);
    BOOST_LOG(warning) << "Unable to register RTSP launch ticket for client "sv
                       << logging::quoted_name(launch_session->client_name) << ": result="sv << static_cast<int>(result);
    return false;
  }

  template <class T>
  struct tunnel;

  template <>
  struct tunnel<SunshineHTTPS> {
    static auto constexpr to_string = "HTTPS"sv;
  };

  template <>
  struct tunnel<web::HTTP> {
    static auto constexpr to_string = "NONE"sv;
  };

  template <class T>
  void
  print_req(std::shared_ptr<typename web::ServerBase<T>::Request> request) {
    auto debug_flag = debug.open_record();
    auto verbose_flag = verbose.open_record();
    if (!debug_flag && !verbose_flag) {
      return;
    }
    std::ostringstream log_stream;
    log_stream << "Request - Protocol: " << tunnel<T>::to_string
               << ", IP: " << request->remote_endpoint().address().to_string()
               << ", PORT: " << request->remote_endpoint().port()
               << ", METHOD: " << request->method
               << ", PATH: " << request->path;

    if (verbose_flag) {
      // Headers stay disabled because authentication and proxy headers may
      // contain credentials. Query values are limited to protocol fields that
      // are useful for launch diagnostics and are not client credentials.
      /*
      // Headers
      if (!request->header.empty()) {
        log_stream << ", HEADERS: ";
        bool first = true;
        for (auto &[name, val] : request->header) {
          if (!first) log_stream << ", ";
          log_stream << name << "=" << val;
          first = false;
        }
      }
      */

      static constexpr std::array safe_query_parameters {
        "appid"sv,
        "clientname"sv,
        "continuousAudio"sv,
        "corever"sv,
        "customScreenMode"sv,
        "physicalScreenMode"sv,
        "display_name"sv,
        "gamepad"sv,
        "gcmap"sv,
        "hdrMode"sv,
        "localAudioPlayMode"sv,
        "mode"sv,
        "sops"sv,
        "surroundAudioInfo"sv,
        "surroundParams"sv,
        "touchKeyboard"sv,
        "uniqueid"sv,
        "useVdd"sv,
      };
      auto query_params = request->parse_query_string_ci();
      http_util::append_allowed_request_log_fields(
        log_stream,
        ", PARAMS: "sv,
        query_params,
        safe_query_parameters,
        "&"sv);
    }
    BOOST_LOG(debug) << log_stream.str();
  }

  template <class T>
  void
  print_request_ip(std::shared_ptr<typename web::ServerBase<T>::Request> request, const std::string &message) {
    BOOST_LOG(info) << message << " from IP: " << request->remote_endpoint().address().to_string() << ", Port: " << request->remote_endpoint().port();
  }

  template <class T>
  void
  print_request_warning_ip(std::shared_ptr<typename web::ServerBase<T>::Request> request, const std::string &message) {
    // Query strings may contain launch keys, so warnings only include routing context.
    BOOST_LOG(warning) << message << " from IP: " << request->remote_endpoint().address().to_string() << ", Port: " << request->remote_endpoint().port();
  }

  template <class T>
  void
  not_found(std::shared_ptr<typename web::ServerBase<T>::Response> response, std::shared_ptr<typename web::ServerBase<T>::Request> request) {
    print_req<T>(request);

    // Security hardening: Return 444 for root paths to prevent probing
    if (blocked_paths.count(request->path)) {
      response->close_connection_after_response = true;
      response->write(static_cast<web::StatusCode>(444));
      return;
    }

    pt::ptree tree;
    tree.put("root.<xmlattr>.status_code", 404);

    std::ostringstream data;

    pt::write_xml(data, tree);
    response->write(web::StatusCode::not_found, data.str());
    response->close_connection_after_response = true;
  }

  template <class T>
  void
  serverinfo(std::shared_ptr<typename web::ServerBase<T>::Response> response, std::shared_ptr<typename web::ServerBase<T>::Request> request) {
    print_req<T>(request);

    // the codec support below is what the encoder probe found: the probe is still running for a short time after the port opens
    if (!startup::probe_gate().wait_for(startup::request_wait_bound)) {
      pt::ptree starting;
      starting.put("root.<xmlattr>.status_code", 503);
      starting.put("root.<xmlattr>.status_message", startup::starting_message());
      std::ostringstream data;
      pt::write_xml(data, starting);
      response->write(data.str());
      response->close_connection_after_response = true;
      return;
    }

    // A paired serverinfo poll may carry the same user agent as pairing. Use
    // it to enrich the family record without moving last_seen; only an
    // actual family/version/OS change is persisted.
    if constexpr (std::is_same_v<SunshineHTTPS, T>) {
      const auto client_uuid = request->client_uuid;
      if (!client_uuid.empty()) {
        auto observation = make_family_observation(request->parse_query_string_ci(), request->header);
        observation.now = 0;
        observe_client_family(client_uuid, observation);
      }
    }

    int pair_status = 0;
    if constexpr (std::is_same_v<SunshineHTTPS, T>) {
      auto args = request->parse_query_string_ci();
      auto clientID = args.find("uniqueid"s);

      if (clientID != std::end(args)) {
        pair_status = 1;
      }
    }

    auto local_endpoint = request->local_endpoint();

    pt::ptree tree;

    tree.put("root.<xmlattr>.status_code", 200);
    tree.put("root.hostname", config::nvhttp.sunshine_name);

    tree.put("root.appversion", VERSION);
    tree.put("root.GfeVersion", GFE_VERSION);
    tree.put("root.SunshineVersion", std::string { build_info::product_name() } + " " + build_info::version());
    tree.put("root.uniqueid", http::unique_id);
    tree.put("root.HttpsPort", net::map_port(PORT_HTTPS));
    tree.put("root.ExternalPort", net::map_port(PORT_HTTP));
    tree.put("root.MaxLumaPixelsHEVC", video::active_hevc_mode > 1 ? "1869449984" : "0");

    // Only include the MAC address for requests sent from paired clients over HTTPS.
    // For HTTP requests, use a placeholder MAC address that Moonlight knows to ignore.
    if constexpr (std::is_same_v<SunshineHTTPS, T>) {
      tree.put("root.mac", platf::get_mac_address(net::addr_to_normalized_string(local_endpoint.address())));
    }
    else {
      tree.put("root.mac", "00:00:00:00:00:00");
    }

    // Moonlight clients track LAN IPv6 addresses separately from LocalIP which is expected to
    // always be an IPv4 address. If we return that same IPv6 address here, it will clobber the
    // stored LAN IPv4 address. To avoid this, we need to return an IPv4 address in this field
    // when we get a request over IPv6.
    //
    // HACK: We should return the IPv4 address of local interface here, but we don't currently
    // have that implemented. For now, we will emulate the behavior of GFE+GS-IPv6-Forwarder,
    // which returns 127.0.0.1 as LocalIP for IPv6 connections. Moonlight clients with IPv6
    // support know to ignore this bogus address.
    if (local_endpoint.address().is_v6() && !local_endpoint.address().to_v6().is_v4_mapped()) {
      tree.put("root.LocalIP", "127.0.0.1");
    }
    else {
      tree.put("root.LocalIP", net::addr_to_normalized_string(local_endpoint.address()));
    }

    uint32_t codec_mode_flags = SCM_H264;
    if (video::last_encoder_probe_supported_yuv444_for_codec[0]) {
      codec_mode_flags |= SCM_H264_HIGH8_444;
    }
    if (video::active_hevc_mode >= 2) {
      codec_mode_flags |= SCM_HEVC;
      if (video::last_encoder_probe_supported_yuv444_for_codec[1]) {
        codec_mode_flags |= SCM_HEVC_REXT8_444;
      }
    }
    if (video::active_hevc_mode >= 3) {
      codec_mode_flags |= SCM_HEVC_MAIN10;
      if (video::last_encoder_probe_supported_yuv444_for_codec[1]) {
        codec_mode_flags |= SCM_HEVC_REXT10_444;
      }
    }
    if (video::active_av1_mode >= 2) {
      codec_mode_flags |= SCM_AV1_MAIN8;
      if (video::last_encoder_probe_supported_yuv444_for_codec[2]) {
        codec_mode_flags |= SCM_AV1_HIGH8_444;
      }
    }
    if (video::active_av1_mode >= 3) {
      codec_mode_flags |= SCM_AV1_MAIN10;
      if (video::last_encoder_probe_supported_yuv444_for_codec[2]) {
        codec_mode_flags |= SCM_AV1_HIGH10_444;
      }
    }
    tree.put("root.ServerCodecModeSupport", codec_mode_flags);
    auto current_appid = proc::proc.running();
    tree.put("root.PairStatus", pair_status);
    tree.put("root.currentgame", current_appid);
    tree.put("root.state", current_appid > 0 ? "SUNSHINE_SERVER_BUSY" : "SUNSHINE_SERVER_FREE");
    tree.put("root.appListEtag", proc::proc.get_apps_etag());
    client_interface::append_serverinfo(tree, pair_status == 1);
    // AI capability: inform client if AI proxy is available
    tree.put("root.AiCapability", ai::isAiEnabled() ? 1 : 0);

#ifdef _WIN32
    tree.put("root.FoundationPhysicalScreenModes", 1);
    tree.put("root.VddCapabilityVersion", display_device::vdd_capability::capability_version);
#else
    tree.put("root.VddCapabilityVersion", 0);
#endif

    std::ostringstream data;

    pt::write_xml(data, tree);
    response->write(data.str());
  }

  // Both HTTP paths hold stream_start_mutex. Keep the reply shape of the incoming request.
  static void
  start_app_locked(bool &host_audio, const req_https_t &request, const args_t &args, pt::ptree &tree,
                   bool &need_to_restore_display_state, bool idle_resume) {
    const auto launch_begin = std::chrono::steady_clock::now();
    const char *result_node = idle_resume ? "resume" : "gamesession";
    const char *result_path = idle_resume ? "root.resume" : "root.gamesession";
    if (
      args.find("rikey"s) == std::end(args) ||
      args.find("rikeyid"s) == std::end(args) ||
      (!idle_resume && args.find("localAudioPlayMode"s) == std::end(args)) ||
      args.find("appid"s) == std::end(args)) {
      tree.put("root.resume", 0);
      tree.put("root.<xmlattr>.status_code", 400);
      tree.put("root.<xmlattr>.status_message", "Missing a required launch parameter");

      return;
    }

    const auto apps = proc::apps_snapshot();
    const auto appid = util::from_view(get_arg(args, "appid"));
    const auto physical_screen_mode = read_physical_screen_mode(args, tree, result_path);
    if (!physical_screen_mode) return;

    auto current_appid = proc::proc.running();
    if (current_appid > 0) {
      tree.put("root.resume", 0);
      tree.put("root.<xmlattr>.status_code", 400);
      tree.put("root.<xmlattr>.status_message", "An app is already running on this host");

      return;
    }

    // Early validation of AppID to prevent starting VDD or other expensive operations
    // if the requested app does not exist.
    const auto id = std::to_string(appid);
    const auto app = std::find_if(apps.begin(), apps.end(), [&](const auto &candidate) { return candidate.id == id; });
    if (app == apps.end() || app->name.empty()) {
      tree.put("root.resume", 0);
      tree.put("root.<xmlattr>.status_code", 404);
      tree.put("root.<xmlattr>.status_message", "App not found");
      BOOST_LOG(error) << "Launch couldn't find app with ID ["sv << appid << ']';
      return;
    }

    // The launch is accepted: the Panel hears about it now, before the display and encoder setup (seconds), so its window is ready when the display is.
    // Whatever ends this request without the app taking the announcement over withdraws it.
    const bool splash_announced = appid > 0 && launch_splash::announce(*app);
    auto withdraw_splash = util::fail_guard([&]() {
      if (splash_announced) {
        launch_splash::cancel_announced();
      }
    });

    if (args.contains("localAudioPlayMode")) host_audio = util::from_view(get_arg(args, "localAudioPlayMode"));
    const bool no_active_sessions = !rtsp_stream::session_starting_or_active();
    const auto launch_session = make_launch_session(host_audio, args, *physical_screen_mode, &*app);
    if (!launch_session) {
      tree.put("root.resume", 0);
      tree.put("root.<xmlattr>.status_code", 500);
      tree.put("root.<xmlattr>.status_message", "Failed to generate launch session credentials");
      return;
    }
    const rtsp_stream::launch_preparation_guard_t launch_preparation;
    if (!no_active_sessions && !bind_physical_screen(tree, *launch_session, result_node)) return;
    launch_session->rtsp_peer_address = net::addr_to_normalized_string(request->remote_endpoint().address());
    const auto fingerprint_match = client_fingerprint::match_client(args);
    launch_session->highly_suspected_unknown_client = fingerprint_match.suspicious;

    // Store the stable client certificate UUID in the launch environment.
    std::string client_cert_uuid = get_client_cert_uuid_from_request(request);
    if (!client_cert_uuid.empty()) {
      launch_session->client_cert_uuid = client_cert_uuid;
      launch_session->env["SUNSHINE_CLIENT_CERT_UUID"] = client_cert_uuid;
      resolve_session_client_name(*launch_session);
      observe_client_family(client_cert_uuid, make_family_observation(args, request->header));
    }
    launch_session->touch_family = request_is_touch_family(args, request->header);
#ifdef _WIN32
    if (!bind_direct_usb_video(request, *launch_session, tree)) {
      tree.put(result_path, 0);
      return;
    }
#endif
#ifdef _WIN32
    const auto touch_keyboard_intent = prepare_touch_keyboard(*launch_session);
#endif
    hdr::resolve_session_target(*launch_session);
    if (launch_session->highly_suspected_unknown_client) {
      BOOST_LOG(warning) << "Launch request highly resembles a known unauthorized client fork"
                         << " [client_uuid=" << client_cert_uuid
                         << ", client_name=" << logging::quoted_name(launch_session->client_name)
                         << ", rule_id=" << fingerprint_match.rule_id
                         << ", rule_revision=" << fingerprint_match.revision
                         << ", rule_source=" << fingerprint_match.source << ']';
    }

    if (no_active_sessions) {
      // We want to prepare display only if there are no active sessions at
      // the moment. This should to be done before probing encoders as it could
      // change display device's state.
      // The display should be restored by the fail guard in case something happens.
      need_to_restore_display_state = true;

      if (!stream_start::prepare_display_and_probe_encoders(tree, *launch_session, true)) {
        tree.put(result_path, 0);

        return;
      }
    }
    const auto launch_prepared = std::chrono::steady_clock::now();
    if (splash_announced) {
      launch_splash::display_ready();
    }

    auto encryption_mode = net::encryption_mode_for_address(request->remote_endpoint().address());
    if (!launch_session->rtsp_cipher && encryption_mode == config::ENCRYPTION_MODE_MANDATORY) {
      BOOST_LOG(error) << "Rejecting client that cannot comply with mandatory encryption requirement"sv;

      tree.put("root.<xmlattr>.status_code", 403);
      tree.put("root.<xmlattr>.status_message", "Encryption is mandatory for this host but unsupported by the client");
      tree.put(result_path, 0);

      return;
    }

#ifdef _WIN32
    launch_session->touch_keyboard_lease = touch_kb::acquire(touch_keyboard_intent);
    if (display_device::resolve_display_intent(config::video, *launch_session).target ==
        display_device::display_intent_t::target_e::vdd) {
      launch_session->nvidia_vsync_lease = nvprefs_instance.acquire_vsync();
    }
#endif

    if (appid > 0) {
      auto err = proc::proc.execute_if_idle(*app, launch_session, proc::launch_origin_e::stream);
      if (err) {
        tree.put("root.<xmlattr>.status_code", err);
        tree.put("root.<xmlattr>.status_message", "Failed to start the specified application");
        tree.put(result_path, 0);

        return;
      }
    }

    {
      const auto launch_started = std::chrono::steady_clock::now();
      const auto millis = [](std::chrono::steady_clock::duration d) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(d).count();
      };
      BOOST_LOG(info) << "Launch timing: display and encoder setup "sv << millis(launch_prepared - launch_begin)
                      << " ms, application start "sv << millis(launch_started - launch_prepared)
                      << " ms, total before the answer "sv << millis(launch_started - launch_begin) << " ms"sv;
    }
    if (!register_launch_ticket(tree, launch_session, result_node)) {
      // The application was started solely for this launch request. Roll it
      // back if the bounded ticket registry cannot publish the handshake.
      if (appid > 0 && proc::proc.running() == appid) {
        proc::proc.terminate();
      }
      return;
    }

    tree.put("root.<xmlattr>.status_code", 200);
    tree.put("root.appInstance", launch_session->app_instance);
    tree.put("root.sessionUrl0", launch_session->rtsp_url_scheme +
                                   net::addr_to_url_escaped_string(request->local_endpoint().address()) + ':' +
                                   std::to_string(net::map_port(rtsp_stream::RTSP_SETUP_PORT)));
    tree.put(result_path, 1);

    reachability::observe_client(
      net::addr_to_normalized_string(request->remote_endpoint().address()),
      reachability::now_epoch_seconds());

    try {
      std::map<std::string, std::string> extra_data {
        { "resolution", std::to_string(launch_session->width) + "x" + std::to_string(launch_session->height) },
        { "fps", std::to_string(launch_session->fps) },
        { "host_audio", launch_session->host_audio ? "true" : "false" }
      };
      if (launch_session->highly_suspected_unknown_client) {
        extra_data.emplace(
          "client_integrity_warning",
          client_fingerprint::suspicious_client_code);
      }
      webhook::send_event_async(webhook::event_t {
        .type = webhook::event_type_t::NV_APP_LAUNCH,
        .timestamp = webhook::get_current_timestamp(),
        .client_name = launch_session->client_name,
        .client_ip = net::addr_to_normalized_string(request->remote_endpoint().address()),
        .server_ip = net::addr_to_normalized_string(request->local_endpoint().address()),
        .app_name = app->name,
        .app_id = appid,
        .session_id = std::to_string(launch_session->id),
        .extra_data = std::move(extra_data) });
    }
    catch (...) {
      BOOST_LOG(error) << "Webhook launch event construction failed"sv;
    }

    // Stream was started successfully, we will restore the state when the app or session terminates
    need_to_restore_display_state = false;
  }

  static bool
  remote_access_allowed(const req_https_t &request) {
    return remote_connect::allows_stream(net::addr_to_normalized_string(request->local_endpoint().address()),
                                         net::addr_to_normalized_string(request->remote_endpoint().address()),
                                         get_client_cert_uuid_from_request(request));
  }

  static void
  deny_remote_access(const resp_https_t &response, std::string_view path) {
    static const std::map<std::string_view, const char *> xml_results {
      { "/launch", "root.gamesession" }, { "/resume", "root.resume" }, { "/cancel", "root.cancel" },
      { "/pcsleep", "root.pcsleep" }, { "/supercmd", "root.supercmd" }, { "/bitrate", "root.bitrate" },
      { "/stream/settings", "root.success" },
    };
    constexpr auto message = "Remote access requires device authorization";
    response->close_connection_after_response = true;
    if (const auto result = xml_results.find(path); result != xml_results.end()) {
      pt::ptree tree;
      tree.put(result->second, 0);
      tree.put("root.<xmlattr>.status_code", 403);
      tree.put("root.<xmlattr>.status_message", message);
      std::ostringstream data;
      pt::write_xml(data, tree);
      response->write(data.str());
    } else {
      const nlohmann::json error {{"success", false}, {"status_code", 403}, {"status_message", message}};
      response->write(web::StatusCode::forbidden, error.dump(), web::CaseInsensitiveMultimap {{"Content-Type", "application/json"}});
    }
  }

  void
  protect_remote_routes(https_server_t &server, const std::function<bool(const req_https_t &)> &allowed) {
    // Only discovery, pairing and enrollment may precede a grant. Check each request, including on keep-alive.
    for (auto &[pattern, methods] : server.resource) {
      for (auto &[method, handler] : methods) {
        if (method == "GET" && (pattern.str == "^/serverinfo$" || pattern.str == "^/pair$")) continue;
        if (method == "POST" && (pattern.str == "^/api/v1/easytier-enrollment/challenge$" ||
                                  pattern.str == "^/api/v1/easytier-enrollment/complete$")) continue;
        handler = [allowed, next = std::move(handler)](resp_https_t response, req_https_t request) {
          if (!allowed(request)) return deny_remote_access(response, request->path);
          next(std::move(response), std::move(request));
        };
      }
    }
  }

  void
  launch(bool &host_audio, resp_https_t response, req_https_t request) {
    std::lock_guard start_lock { stream_start_mutex };
    print_req<SunshineHTTPS>(request);

    print_request_ip<SunshineHTTPS>(request, "Launch request");
    // A grant can be revoked while this request waits for stream_start_mutex.
    if (!remote_access_allowed(request)) return deny_remote_access(response, request->path);

    pt::ptree tree;
    bool need_to_restore_display_state { false };
    auto g = util::fail_guard([&]() {
      std::ostringstream data;

      if (tree.empty()) {
        BOOST_LOG(error) << EMPTY_PROPERTY_TREE_ERROR_MSG;
      }

      pt::write_xml(data, tree);
      response->write(data.str());
      response->close_connection_after_response = true;

      if (need_to_restore_display_state) {
        display_device::session_t::get().restore_state();
      }
    });

    // a stream needs the encoder probe and the input devices; both finish within seconds of the start
    if (!startup::await_stream_ready()) {
      tree.put("root.<xmlattr>.status_code", 503);
      tree.put("root.<xmlattr>.status_message", startup::starting_message());
      return;
    }

    start_app_locked(host_audio, request, request->parse_query_string_ci(), tree, need_to_restore_display_state, false);
  }

  void
  resume(bool &host_audio, resp_https_t response, req_https_t request) {
    std::lock_guard start_lock { stream_start_mutex };
    print_req<SunshineHTTPS>(request);

    print_request_ip<SunshineHTTPS>(request, "Resume request");
    if (!remote_access_allowed(request)) return deny_remote_access(response, request->path);

    pt::ptree tree;
    bool need_to_restore_display_state { false };
    auto g = util::fail_guard([&]() {
      std::ostringstream data;

      if (tree.empty()) {
        BOOST_LOG(error) << EMPTY_PROPERTY_TREE_ERROR_MSG;
      }

      pt::write_xml(data, tree);
      response->write(data.str());
      response->close_connection_after_response = true;

      if (need_to_restore_display_state) {
        display_device::session_t::get().restore_state();
      }
    });

    // If the system is in Away Mode, exit it now since we're resuming a session
    if (platf::is_away_mode_active()) {
      BOOST_LOG(info) << "Exiting Away Mode due to incoming resume request"sv;
      platf::exit_away_mode();
    }

    if (!startup::await_stream_ready()) {
      tree.put("root.<xmlattr>.status_code", 503);
      tree.put("root.<xmlattr>.status_message", startup::starting_message());
      return;
    }

    auto args = request->parse_query_string_ci();
    if (
      args.find("rikey"s) == std::end(args) ||
      args.find("rikeyid"s) == std::end(args)) {
      tree.put("root.resume", 0);
      tree.put("root.<xmlattr>.status_code", 400);
      tree.put("root.<xmlattr>.status_message", "Missing a required resume parameter");

      return;
    }

    const auto expected = find_arg(args, "resumeInstance");
    const auto snapshot = proc::proc.resume_target(expected.has_value());
    if (!snapshot) return resume_conflict(tree, "Application busy");
    const auto &[current_appid, current_instance] = *snapshot;
    // A recovery request must never enter the idle resume-and-launch path.
    if (expected) {
      const auto requested = find_arg(args, "appid");
      if (args.count("resumeInstance") != 1 || args.count("appid") != 1 ||
          !requested || *requested != std::to_string(current_appid) ||
          expected->empty() || *expected != current_instance) {
        return resume_conflict(tree, "Application instance changed");
      }
    }
    if (current_appid == 0) {
      const auto requested = find_arg(args, "appid");
      if (!requested) {
        tree.put("root.resume", 0);
        stream_start::set_sunshine_error(tree, 503, "There is no running app to resume. Start the app again from the client.",
          "NO_APP_TO_RESUME", "The previous session is no longer active or was already stopped.", "relaunch_app_from_client", "session", "resume", true);
        return;
      }
      const auto id = idle_resume::parse_app_id(*requested);
      if (args.count("appid") != 1 || !id) {
        tree.put("root.resume", 0);
        tree.put("root.<xmlattr>.status_code", 400);
        tree.put("root.<xmlattr>.status_message", "Invalid appid");
        return;
      }
      if (!is_client_enabled(get_client_cert_uuid_from_request(request))) {
        tree.put("root.resume", 0);
        tree.put("root.<xmlattr>.status_code", 403);
        tree.put("root.<xmlattr>.status_message", "Client disabled or unpaired");
        return;
      }
      if (rtsp_stream::session_starting_or_active()) {
        tree.put("root.resume", 0);
        tree.put("root.<xmlattr>.status_code", 409);
        tree.put("root.<xmlattr>.status_message", "Another streaming session is starting or active");
        return;
      }
      args.find("appid")->second = std::to_string(*id);
      start_app_locked(host_audio, request, args, tree, need_to_restore_display_state, true);
      return;
    }

    // Newer Moonlight clients send localAudioPlayMode on /resume too,
    // so we should use it if it's present in the args and there are
    // no active sessions we could be interfering with.
    // A session whose ticket is published but whose RTSP handshake is not done yet (or whose launch is still being
    // prepared) is not in session_count() yet, but it owns the display: preparing it again here destroys the virtual display
    // that client is about to capture (a second client's resume did exactly that on 2026-11-12 15:10).
    const auto physical_screen_mode = read_physical_screen_mode(args, tree, "root.resume");
    if (!physical_screen_mode) return;
    const bool no_active_sessions = !rtsp_stream::session_starting_or_active();
    const bool session_starting = !no_active_sessions && rtsp_stream::session_count() == 0;
    if (session_starting) {
      BOOST_LOG(info) << "Resume while another session is starting: keeping its display and encoder setup"sv;
    }
    if (no_active_sessions && args.find("localAudioPlayMode"s) != std::end(args)) {
      host_audio = util::from_view(get_arg(args, "localAudioPlayMode"));
    }
    // Resume requests need not include an appid. Resolve per-app enhancement
    // settings against the running app rather than treating it as Auto.
    if (args.find("appid"s) == std::end(args)) {
      args.emplace("appid", std::to_string(current_appid));
    }
    const auto launch_session = make_launch_session(host_audio, args, *physical_screen_mode, nullptr);
    if (!launch_session) {
      tree.put("root.resume", 0);
      tree.put("root.<xmlattr>.status_code", 500);
      tree.put("root.<xmlattr>.status_message", "Failed to generate launch session credentials");
      return;
    }
    const rtsp_stream::launch_preparation_guard_t launch_preparation;
    launch_session->app_instance = current_instance;
    launch_session->require_same_instance = expected.has_value();
    if (!no_active_sessions && !bind_physical_screen(tree, *launch_session, "resume")) return;
    if (launch_session->width <= 0 || launch_session->height <= 0 || launch_session->fps <= 0) {
      BOOST_LOG(warning) << "Resume request has no usable mode; keeping the current display resolution and refresh rate for compatibility. "sv
                            "Update Moonlight-Switch to a version that sends mode on Resume when one is available."sv;
    }
    launch_session->rtsp_peer_address = net::addr_to_normalized_string(request->remote_endpoint().address());
    const auto fingerprint_match = client_fingerprint::match_client(args);
    launch_session->highly_suspected_unknown_client = fingerprint_match.suspicious;

    // Get client certificate UUID (stable client identifier) and store it in env
    std::string client_cert_uuid = get_client_cert_uuid_from_request(request);
    if (!client_cert_uuid.empty()) {
      launch_session->client_cert_uuid = client_cert_uuid;
      launch_session->env["SUNSHINE_CLIENT_CERT_UUID"] = client_cert_uuid;
      resolve_session_client_name(*launch_session);
      observe_client_family(client_cert_uuid, make_family_observation(args, request->header));
    }
    launch_session->touch_family = request_is_touch_family(args, request->header);
#ifdef _WIN32
    if (!bind_direct_usb_video(request, *launch_session, tree)) {
      tree.put("root.resume", 0);
      return;
    }
#endif
#ifdef _WIN32
    const auto touch_keyboard_intent = prepare_touch_keyboard(*launch_session);
#endif
    hdr::resolve_session_target(*launch_session);
    if (launch_session->highly_suspected_unknown_client) {
      BOOST_LOG(warning) << "Resume request highly resembles a known unauthorized client fork"
                         << " [client_uuid=" << client_cert_uuid
                         << ", client_name=" << logging::quoted_name(launch_session->client_name)
                         << ", rule_id=" << fingerprint_match.rule_id
                         << ", rule_revision=" << fingerprint_match.revision
                         << ", rule_source=" << fingerprint_match.source << ']';
    }

    // Keep a guarded display change and its rollback in the same app generation.
    // The rollback guard runs before unlocking, and before writing the HTTP reply.
    proc::proc_t::resume_guard_t display_owner;
    auto rollback = util::fail_guard([&]() {
      if (display_owner.lock && need_to_restore_display_state) {
        need_to_restore_display_state = false;
        display_device::session_t::get().restore_state(false, std::move(launch_session->privacy_lease));
      }
    });
    if (no_active_sessions) {
      display_owner = proc::proc.lock_resume_instance(*launch_session);
      if (const auto error = display_owner.error()) return resume_conflict(tree, error);
      // Prepare before publishing the ticket so the handshake expiration
      // window starts only when the host is ready to accept RTSP.
      if (!stream_start::prepare_display_and_probe_encoders(tree, *launch_session, false)) {
        tree.put("root.resume", 0);
        return;
      }
      need_to_restore_display_state = true;
      launch_session->owns_resume_display = expected.has_value() && !launch_session->privacy_lease;
    }

    auto encryption_mode = net::encryption_mode_for_address(request->remote_endpoint().address());
    if (!launch_session->rtsp_cipher && encryption_mode == config::ENCRYPTION_MODE_MANDATORY) {
      BOOST_LOG(error) << "Rejecting client that cannot comply with mandatory encryption requirement"sv;

      tree.put("root.<xmlattr>.status_code", 403);
      tree.put("root.<xmlattr>.status_message", "Encryption is mandatory for this host but unsupported by the client");
      tree.put("root.resume", 0);

      return;
    }

#ifdef _WIN32
    launch_session->touch_keyboard_lease = touch_kb::acquire(touch_keyboard_intent);
    if (display_device::resolve_display_intent(config::video, *launch_session).target ==
        display_device::display_intent_t::target_e::vdd) {
      launch_session->nvidia_vsync_lease = nvprefs_instance.acquire_vsync();
    }
#endif

    if (!register_launch_ticket(tree, launch_session, "resume")) {
      return;
    }
    need_to_restore_display_state = false;
    if (display_owner.lock) display_owner.lock.unlock();

    tree.put("root.<xmlattr>.status_code", 200);
    if (!launch_session->app_instance.empty()) tree.put("root.appInstance", launch_session->app_instance);
    tree.put("root.sessionUrl0", launch_session->rtsp_url_scheme +
                                   net::addr_to_url_escaped_string(request->local_endpoint().address()) + ':' +
                                   std::to_string(net::map_port(rtsp_stream::RTSP_SETUP_PORT)));
    tree.put("root.resume", 1);
    // The app already runs. The Panel shows the launch splash only if the game's window is still missing a moment after this.
    if (const auto running_app = proc::proc.running(); running_app > 0 && !proc::proc.get_app_cmd(running_app).empty()) {
      const auto &apps = proc::proc.get_apps();
      const auto app = std::find_if(apps.begin(), apps.end(), [&](const auto &candidate) { return candidate.id == std::to_string(running_app); });
      if (app != apps.end() && launch_splash::begin(*app, launch_splash::kind_e::resume)) {
        if (const auto pid = proc::proc.get_running_pid()) {
          launch_splash::note_started(static_cast<std::uint32_t>(*pid), true);
        }
      }
    }
    reachability::observe_client(
      net::addr_to_normalized_string(request->remote_endpoint().address()),
      reachability::now_epoch_seconds());

    try {
      const auto app_id = proc::proc.running();
      std::map<std::string, std::string> extra_data {
        { "resolution", std::to_string(launch_session->width) + "x" + std::to_string(launch_session->height) },
        { "fps", std::to_string(launch_session->fps) },
        { "host_audio", launch_session->host_audio ? "true" : "false" }
      };
      if (launch_session->highly_suspected_unknown_client) {
        extra_data.emplace(
          "client_integrity_warning",
          client_fingerprint::suspicious_client_code);
      }
      webhook::send_event_async(webhook::event_t {
        .type = webhook::event_type_t::NV_APP_RESUME,
        .timestamp = webhook::get_current_timestamp(),
        .client_name = launch_session->client_name,
        .client_ip = net::addr_to_normalized_string(request->remote_endpoint().address()),
        .server_ip = net::addr_to_normalized_string(request->local_endpoint().address()),
        .app_name = proc::proc.get_app_name(app_id),
        .app_id = app_id,
        .session_id = std::to_string(launch_session->id),
        .extra_data = std::move(extra_data) });
    }
    catch (...) {
      BOOST_LOG(error) << "Webhook resume event construction failed"sv;
    }
  }

  void
  cancel(resp_https_t response, req_https_t request) {
    print_req<SunshineHTTPS>(request);

    print_request_ip<SunshineHTTPS>(request, "Cancel request");

    pt::ptree tree;
    auto g = util::fail_guard([&]() {
      std::ostringstream data;

      pt::write_xml(data, tree);
      response->write(data.str());
      response->close_connection_after_response = true;
    });

    const auto client_cert_uuid = get_client_cert_uuid_from_request(request);
    if (client_cert_uuid.empty()) {
      tree.put("root.cancel", 0);
      tree.put("root.<xmlattr>.status_code", 401);
      tree.put("root.<xmlattr>.status_message", "Unable to identify the authenticated client");
      return;
    }

    tree.put("root.cancel", 1);
    tree.put("root.<xmlattr>.status_code", 200);

    // GameStream 的 /cancel 表示退出当前应用，而普通断开由 RTSP/控制通道处理。
    // 清理可能需要等待编码器和应用退出，不能阻塞 NVHTTP 工作线程。
    stream::session::request_global_cancel("Global app cancel"sv);
  }

  void
  sleep(resp_https_t response, req_https_t request) {
    print_req<SunshineHTTPS>(request);

    bool success = true;
    switch (config::nvhttp.sleep_mode) {
      case config::SLEEP_MODE_HIBERNATE:
        BOOST_LOG(info) << "Sleep command: hibernate (S4)"sv;
        success = platf::system_hibernate();
        break;
      case config::SLEEP_MODE_AWAY:
        BOOST_LOG(info) << "Sleep command: away mode (display off)"sv;
        platf::enter_away_mode();
        break;
      case config::SLEEP_MODE_SUSPEND:
      default:
        BOOST_LOG(info) << "Sleep command: suspend (S3)"sv;
        success = platf::system_sleep();
        break;
    }

    if (!success) {
      BOOST_LOG(warning) << "Sleep command failed"sv;
    }

    pt::ptree tree;
    tree.put("root.pcsleep", success ? 1 : 0);
    tree.put("root.<xmlattr>.status_code", success ? 200 : 500);

    std::ostringstream data;

    pt::write_xml(data, tree);
    response->write(data.str());
    response->close_connection_after_response = true;
  }

  void
  setup(const std::string &pkey, const std::string &cert) {
    pairing::set_credentials(pkey, cert);
  }

  void
  start() {
    auto shutdown_event = mail::man->event<bool>(mail::shutdown);

    auto port_http = net::map_port(PORT_HTTP);
    auto port_https = net::map_port(PORT_HTTPS);
    auto address_family = net::af_from_enum_string(config::sunshine.address_family);

    bool clean_slate = config::sunshine.flags[config::flag::FRESH_STATE];
    bool close_verify_safe = config::sunshine.flags[config::flag::CLOSE_VERIFY_SAFE];
    if (close_verify_safe) {
      BOOST_LOG(warning) << "SSL close safe verify: " << close_verify_safe;
    }

    if (!clean_slate) {
      pairing::load_state();
    }

    auto pkey = file_handler::read_file(config::nvhttp.pkey.c_str());
    auto cert = file_handler::read_file(config::nvhttp.cert.c_str());
    setup(pkey, cert);
    auto remote_cleanup = util::fail_guard([]() {
      remote_connect::release_for_host_shutdown();
    });
    if (remote_connect::start_if_enabled() == remote_connect::settings_result_e::invalid) {
      BOOST_LOG(warning) << "Unable to load remote-connect.json; remote access stays off";
    }
    std::jthread remote_retry { remote_connect::retry_failed_settings };
    std::jthread remote_worker { remote_connect::supervise_runtime };

    // resume doesn't always get the parameter "localAudioPlayMode"
    // launch will store it in host_audio
    bool host_audio {};

    auto bind_address = net::get_bind_address(address_family);
    auto is_client_paired = [](std::string_view client_uuid) {
      if (client_uuid.empty()) {
        return false;
      }

      const auto clients = nvhttp::get_all_clients();
      for (const auto &client : clients) {
        if (client.value("enabled", true) && client.contains("uuid") && client["uuid"].is_string() && std::string_view { client["uuid"].get_ref<const std::string &>() } == client_uuid) {
          return true;
        }
      }
      return false;
    };

    auto &file_mapping_service = file_mapping::host_service();
    file_mapping::service_t::config_t file_mapping_config;
    file_mapping_config.bind_address = bind_address.empty() ? "0.0.0.0" : bind_address;
    file_mapping_config.port = config::nvhttp.file_mapping_port;
    file_mapping_config.certificate_file = config::nvhttp.cert;
    file_mapping_config.private_key_file = config::nvhttp.pkey;
    file_mapping_config.mappings_json = config::nvhttp.file_mappings;
    file_mapping_config.authorize_client = is_client_paired;
    file_mapping_config.authorization_for_client = pairing::session_authorization;
    file_mapping_service.start(std::move(file_mapping_config));

#ifdef _WIN32
    std::jthread usb_stream_tunnel_worker;
    if (config::nvhttp.usb_wired_streaming_enabled) {
      auto tunnel_address = bind_address;
      if (tunnel_address.empty() || tunnel_address == "0.0.0.0") tunnel_address = "127.0.0.1";
      if (tunnel_address == "::") tunnel_address = "::1";
      usb_stream_tunnel_worker = std::jthread {
        usb_stream_tunnel::run,
        http::unique_id,
        config::nvhttp.sunshine_name,
        tunnel_address,
        usb_stream_tunnel::ports_t { port_http, port_https, net::map_port(rtsp_stream::RTSP_SETUP_PORT),
          net::map_port(stream::VIDEO_STREAM_PORT), net::map_port(stream::CONTROL_PORT),
          net::map_port(stream::AUDIO_STREAM_PORT), net::map_port(stream::MIC_STREAM_PORT) },
        [] { return uuid_util::uuid_t::generate().string(); }
      };
      BOOST_LOG(info) << "VoidLink USB streaming enabled"sv;
    }
#endif

    // USB forwarding requires explicit host opt-in. Credentials are generated
    // per service lifetime and delivered only over the paired HTTPS connection.
    remote_usb::reverse_tunnel_service reverse_tunnel_service;
    std::string usb_forwarding_token;
    bool usb_forwarding_available = false;
    if (config::nvhttp.usb_forwarding_enabled) {
      const auto token_bytes = crypto::rand(32);
      if (token_bytes.size() == 32) {
        usb_forwarding_token = util::hex_vec(token_bytes);
        remote_usb::reverse_tunnel_config tunnel_config;
        tunnel_config.bind_address = bind_address.empty() ? "0.0.0.0" : bind_address;
        // Resolve after the main port has been parsed. Its validated range
        // reserves +21 for RTSP, so +7 cannot overflow a uint16_t.
        tunnel_config.port = config::nvhttp.usb_forwarding_port != 0 ? config::nvhttp.usb_forwarding_port : net::map_port(7);
        tunnel_config.session_token = usb_forwarding_token;
        tunnel_config.certificate_file = config::nvhttp.cert;
        tunnel_config.private_key_file = config::nvhttp.pkey;
        tunnel_config.verify_client_cert = [](X509 *cert) {
          return pairing::verify_client_certificate(cert, false) == nullptr;
        };
        tunnel_config.authorization_for_cert = [](X509 *cert, const auto &local, const auto &peer) -> client_session::authorization_ref_t {
          const auto uuid = pairing::client_uuid_for_cert(cert);
          if (uuid.empty() || !remote_connect::allows_stream(net::addr_to_normalized_string(local), net::addr_to_normalized_string(peer), uuid)) return {};
          return pairing::session_authorization(std::string_view { uuid });
        };
        // Optional USB forwarding must never claim a core TCP listener first.
        const auto tunnel_port = tunnel_config.port;
        const bool reserved_port = tunnel_port == port_http || tunnel_port == port_https ||
                                   tunnel_port == net::map_port(confighttp::PORT_HTTPS) ||
                                   tunnel_port == net::map_port(rtsp_stream::RTSP_SETUP_PORT);
        if (!reserved_port) {
          usb_forwarding_available = reverse_tunnel_service.start(std::move(tunnel_config));
        }
        else {
          BOOST_LOG(warning) << "Remote USB forwarding port conflicts with a core TCP listener";
        }
      }
      if (!usb_forwarding_available) {
        usb_forwarding_token.clear();
        BOOST_LOG(warning) << "Remote USB forwarding unavailable";
      }
    }

    network_probe::service_t network_probe_service;
    https_server_t https_server { config::nvhttp.cert, config::nvhttp.pkey };
    http_server_t http_server;

    https_server.verify = [close_verify_safe](SSL *ssl) { return pairing::verify_https_peer(ssl, close_verify_safe); };
    https_server.identify = pairing::client_uuid_for_cert;
    https_server.on_verify_failed = pairing::reject_https_peer;

    https_server.default_resource["GET"] = not_found<SunshineHTTPS>;
    https_server.resource["^/serverinfo$"]["GET"] = serverinfo<SunshineHTTPS>;
    https_server.resource["^/pair$"]["GET"] = pairing::pair_https;
    https_server.resource["^/applist$"]["GET"] = apps::list;
    https_server.resource["^/api/v1/easytier-enrollment/challenge$"]["POST"] = easytier_enrollment::challenge;
    https_server.resource["^/api/v1/easytier-enrollment/complete$"]["POST"] = easytier_enrollment::complete;
    https_server.resource["^/api/v1/usb-forwarding$"]["GET"] =
      [&](resp_https_t resp, req_https_t req) {
        const web::CaseInsensitiveMultimap headers {
          { "Content-Type", "application/json" },
          { "Cache-Control", "no-store" },
        };
        // Do not trust the caller-supplied uniqueid, or relaxed TLS verification.
        // Keep-alive identity is cached at handshake; pairing may since be revoked.
        if (!is_client_paired(get_client_cert_uuid_from_request(req))) {
          resp->write(web::StatusCode::unauthorized,
            "{\"error\":\"pairing_required\"}", headers);
          return;
        }
        nlohmann::json body {
          { "version", 1 },
          { "enabled", config::nvhttp.usb_forwarding_enabled },
          { "available", usb_forwarding_available },
          { "reason", !config::nvhttp.usb_forwarding_enabled ? "disabled" :
                      usb_forwarding_available               ? "ready" :
                                                               "unavailable" },
        };
        if (usb_forwarding_available) {
          body["port"] = reverse_tunnel_service.bound_port();
          body["token"] = usb_forwarding_token;
        }
        resp->write(web::StatusCode::ok, body.dump(), headers);
      };
    https_server.resource["^/appasset$"]["GET"] = apps::asset;
    https_server.resource["^/displays$"]["GET"] = display_control::get_displays;
    https_server.resource["^/display-scale-options$"]["GET"] = display_scale::get_options;
    https_server.resource["^/display-scale$"]["POST"] = display_scale::set;
    https_server.resource["^/rotate-display$"]["GET"] = display_control::rotate;
    https_server.resource["^/launch$"]["GET"] = [&host_audio](auto resp, auto req) { launch(host_audio, resp, req); };
    https_server.resource["^/resume$"]["GET"] = [&host_audio](auto resp, auto req) { resume(host_audio, resp, req); };
    https_server.resource["^/cancel$"]["GET"] = cancel;
    https_server.resource["^/pcsleep$"]["GET"] = sleep;
    https_server.resource["^/supercmd$"]["GET"] = apps::exec_super_cmd;
    https_server.resource["^/bitrate$"]["GET"] = dynamic_params::change_bitrate;
    https_server.resource["^/stream/settings$"]["GET"] = dynamic_params::change;
    https_server.resource["^/sessions$"]["GET"] = sessions::get;

    // Clipboard blob routes are mirrored onto nvhttp so paired Moonlight
    // clients can reuse their existing certificate-authenticated GameStream
    // channel for large clipboard payloads. The local GUI agent continues to
    // use the confighttp /api/v1/clipboard/* endpoints on loopback.
    https_server.resource["^/api/v1/clipboard/blob$"]["POST"] = clipboard_api::upload_blob;
    https_server.resource["^/api/v1/clipboard/blob/([A-Za-z0-9_\\-]{1,128})$"]["GET"] = clipboard_api::get_blob;
    // Files copied with clipboard sync: downloads and chunk answers (src/file_transfer).
    file_transfer_http::register_paired_routes(https_server);
#ifdef _WIN32
    auto drop = [](auto resp, auto req) { file_drop::device(resp, *req); };
    https_server.resource["^/api/v1/file-drop/capability$"]["GET"] = drop;
    https_server.resource["^/api/v1/file-drop/jobs$"]["POST"] = drop;
    https_server.resource["^/api/v1/file-drop/jobs/([a-f0-9]{32})$"]["GET"] = drop;
    https_server.resource["^/api/v1/file-drop/jobs/([a-f0-9]{32})/cancel$"]["POST"] = drop;
#endif

    https_server.resource["^/api/v1/file-mapping/capability$"]["GET"] =
      [&](resp_https_t resp, req_https_t req) {
        auto header_value = [](const web::CaseInsensitiveMultimap &headers, const std::string &name) {
          auto it = headers.find(name);
          return it == headers.end() ? std::string {} : it->second;
        };
        auto write_response = [](resp_https_t response, const file_mapping_http::http_response_t &out) {
          response->write(out.status, out.body, out.headers);
        };

        write_response(
          std::move(resp),
          file_mapping_service.make_capability_response(
            get_client_cert_uuid_from_request(req),
            header_value(req->header, "host")));
      };

    https_server.resource["^/api/v1/file-mapping/session$"]["GET"] =
      [](resp_https_t resp, req_https_t req) {
        auto out = file_mapping_http::make_session_placeholder_response(req->header);
        resp->write(out.status, out.body, out.headers);
      };

    // ABR (Adaptive Bitrate) API routes - client-facing with cert auth
    https_server.resource["^/api/abr/capabilities$"]["GET"] = abr_api::capabilities;
    https_server.resource["^/api/abr$"]["POST"] = abr_api::configure;
    https_server.resource["^/api/abr/feedback$"]["POST"] = abr_api::feedback;

    // Startup bandwidth probe API. These routes inherit nvhttp's paired-client
    // mTLS authentication and are intentionally absent from the HTTP server.
    https_server.resource["^/api/network/capabilities$"]["GET"] =
      [&network_probe_service](resp_https_t resp, req_https_t req) {
        network_probe_service.capabilities(std::move(resp), std::move(req));
      };
    https_server.resource["^/api/network/probe$"]["GET"] =
      [&network_probe_service](resp_https_t resp, req_https_t req) {
        network_probe_service.probe(std::move(resp), std::move(req));
      };

    // AI LLM proxy route uses client cert auth from pairing.
    https_server.resource["^/ai/completions$"]["POST"] = ai_api::completions;

    https_server.config.reuse_address = true;
    https_server.config.address = bind_address;
    https_server.config.port = port_https;
    // Run nvhttps server with a small thread pool. The HTTPS endpoint serves
    // SSL handshakes + request handlers on the same io_service. With the default
    // single thread, any slow handshake / aborted SSL cleanup (e.g. a client
    // sending TCP RST while in-flight HTTP/2 streams are open) blocks accept
    // for all other clients until Sunshine is restarted. Multiple worker
    // threads keep the listener responsive under such conditions.
    https_server.config.thread_pool_size = 4;

    http_server.default_resource["GET"] = not_found<web::HTTP>;
    http_server.resource["^/serverinfo$"]["GET"] = serverinfo<web::HTTP>;
    http_server.resource["^/pair$"]["GET"] = pairing::pair_http;

    http_server.config.reuse_address = true;
    http_server.config.address = net::get_bind_address(address_family);
    http_server.config.port = port_http;

    auto accept_and_run_https = [&](nvhttp::https_server_t *server) {
      try {
        BOOST_LOG(info) << "Starting nvhttps server on port ["sv << server->config.port << "]";
        protect_remote_routes(*server, remote_access_allowed);
        server->start();
      }
      catch (boost::system::system_error &err) {
        // It's possible the exception gets thrown after calling server->stop() from a different thread
        if (shutdown_event->peek()) {
          return;
        }
        BOOST_LOG(fatal) << "Couldn't start nvhttps server on ports ["sv << server->config.port << "]: "sv << err.what();
        shutdown_event->raise(true);
        return;
      }
      catch (const std::exception &err) {
        if (shutdown_event->peek()) {
          return;
        }
        BOOST_LOG(fatal) << "nvhttps server stopped on ports ["sv << server->config.port << "]: "sv << err.what();
        shutdown_event->raise(true);
        return;
      }
    };

    auto accept_and_run_http = [&](nvhttp::http_server_t *server) {
      try {
        BOOST_LOG(info) << "Starting nvhttp server on port ["sv << server->config.port << "]";
        server->start();
      }
      catch (boost::system::system_error &err) {
        // It's possible the exception gets thrown after calling server->stop() from a different thread
        if (shutdown_event->peek()) {
          return;
        }

        BOOST_LOG(fatal) << "Couldn't start nvhttp server on ports ["sv << server->config.port << "]: "sv << err.what();
        shutdown_event->raise(true);
        return;
      }
      catch (const std::exception &err) {
        if (shutdown_event->peek()) {
          return;
        }
        BOOST_LOG(fatal) << "nvhttp server stopped on ports ["sv << server->config.port << "]: "sv << err.what();
        shutdown_event->raise(true);
        return;
      }
    };
    std::thread ssl { accept_and_run_https, &https_server };
    std::thread tcp { accept_and_run_http, &http_server };

    shutdown_event->view();
    remote_retry.request_stop();
    remote_retry.join();

    /* Stop the public HTTP listeners first.  Once their worker threads have
     * joined, no capability request or route callback can race broker/host
     * teardown below. */
    ai::http::shutdown_streams();
    https_server.stop();
    http_server.stop();
    ssl.join();
    tcp.join();

    reverse_tunnel_service.stop();
    file_mapping_service.stop();
  }

}  // namespace nvhttp
