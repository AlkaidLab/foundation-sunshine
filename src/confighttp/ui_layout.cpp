/**
 * @file src/confighttp/ui_layout.cpp
 * @brief Host-side UI layout document routes of the Web UI server.
 *
 *   GET /api/ui/home-layout  the saved document {v, at, layout, stacks}; 204 while nothing was saved
 *   PUT /api/ui/home-layout  replace the document wholesale; the clients resolve conflicts by at-time
 *
 * foundation-ui keeps the overview layout of one host in this document, so the Panel and the Web UI of
 * the same host draw the same cards in the same order (docs/home-tiles.md of foundation-ui, "One layout
 * per host" [ds5-foundation-ui-home-tiles-20261201]). A host without the route answers 404/405/501,
 * which the clients treat as "not supported": they keep the layout on the device. This host implements
 * the contract instead, so the answers follow it exactly.
 */
#define BOOST_BIND_GLOBAL_PLACEHOLDERS

#include "ui_layout.h"

#include "src/config.h"
#include "src/confighttp/auth.h"
#include "src/confighttp/common.h"
#include "src/file_handler.h"
#include "src/logging.h"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <nlohmann/json.hpp>

using namespace std::literals;
using json = nlohmann::json;

namespace confighttp::ui_layout {
  using namespace confighttp;

  namespace {
    // The document is the overview's cards, sizes and stacks: hundreds of short names at most. Anything
    // clearly beyond that is refused instead of stored.
    constexpr std::size_t MAX_BODY_BYTES = 256 * 1024;
    std::mutex document_mutex;

    std::filesystem::path
    document_path() {
      const auto config_file = file_handler::path_from_utf8(config::sunshine.config_file);
      return (config_file.has_parent_path() ? config_file.parent_path() : std::filesystem::current_path()) /
             "ui-home-layout.json";
    }

    bool
    matches_contract(const json &document) {
      // The clients read v, at and layout back; a document outside the contract would make them re-read
      // forever. Answer 204 instead, which is the contract's "nothing saved yet".
      return document.is_object() && document.contains("v") && document["v"] == 1 &&
             document.contains("layout") && document["layout"].is_object() && document.contains("at") &&
             document["at"].is_number() && std::isfinite(document["at"].get<double>()) &&
             (!document.contains("stacks") || document["stacks"].is_object());
    }

    void
    getHomeLayout(resp_https_t response, req_https_t request) {
      if (!authenticate(response, request)) return;

      std::lock_guard lock(document_mutex);
      std::ifstream in(document_path(), std::ios::binary);
      if (!in) {
        response->write(web::StatusCode::no_content);
        return;
      }
      const std::string contents((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      json document;
      try {
        document = json::parse(contents);
      }
      catch (...) {
        // A truncated write (the host lost power mid-save) reads as "nothing saved": the clients keep
        // their local layout and the next save starts a fresh document.
        BOOST_LOG(warning) << "Web UI: the home layout document is unreadable; treating it as empty"sv;
        response->write(web::StatusCode::no_content);
        return;
      }
      if (!matches_contract(document)) {
        BOOST_LOG(warning) << "Web UI: the home layout document is outside the contract; treating it as empty"sv;
        response->write(web::StatusCode::no_content);
        return;
      }
      write_json(response, web::StatusCode::ok, document);
    }

    void
    putHomeLayout(resp_https_t response, req_https_t request) {
      if (!check_content_type(response, request, "application/json")) return;
      if (!authenticate(response, request)) return;
      if (request->content.size() > MAX_BODY_BYTES) {
        write_json_error(response, web::StatusCode::payload_too_large, "too large");
        return;
      }
      json body;
      if (!read_json_body(response, request, body)) return;
      const auto finite_at = body.contains("at") && body["at"].is_number() && std::isfinite(body["at"].get<double>());
      if (!body.is_object() || !body.contains("v") || body["v"] != 1 || !body.contains("layout") ||
          !body["layout"].is_object() || !finite_at || (body.contains("stacks") && !body["stacks"].is_object())) {
        write_json_error(response, web::StatusCode::bad_request, "expected a {v, at, layout, stacks?} document");
        return;
      }

      std::lock_guard lock(document_mutex);
      // Stage next to the document and publish with a rename: a write that fails halfway (disk full)
      // leaves the last saved layout intact instead of a truncated file that reads as "nothing saved".
      const auto path = document_path();
      auto staging = path;
      staging += ".tmp";
      {
        std::ofstream out(staging, std::ios::binary | std::ios::trunc);
        if (!out) {
          write_json_error(response, web::StatusCode::internal_server_error, "cannot store the layout document");
          return;
        }
        out << body.dump();
        out.close();
        if (!out.good()) {
          write_json_error(response, web::StatusCode::internal_server_error, "cannot store the layout document");
          return;
        }
      }
      std::error_code ec;
      std::filesystem::rename(staging, path, ec);
      if (ec) {
        std::filesystem::remove(staging, ec);
        write_json_error(response, web::StatusCode::internal_server_error, "cannot store the layout document");
        return;
      }
      write_json(response, web::StatusCode::ok, json { { "status", true } });
    }
  }  // namespace

  void
  register_routes(https_server_t &server) {
    server.resource["^/api/ui/home-layout$"]["GET"] = getHomeLayout;
    server.resource["^/api/ui/home-layout$"]["PUT"] = putHomeLayout;
  }
}  // namespace confighttp::ui_layout
