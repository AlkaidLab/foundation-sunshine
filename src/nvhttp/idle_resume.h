#pragma once

#include <charconv>
#include <optional>
#include <span>
#include <string_view>

#include "src/default_app_names.h"
#include "src/process.h"

namespace nvhttp::idle_resume {
  struct target_t {
    int status;
    std::optional<int> id;
  };

  inline target_t
  resolve(std::optional<std::string_view> requested, std::span<const proc::ctx_t> apps) {
    if (!requested) {
      // Prefer the marked desktop. Accept the shipped pre-marker templates only when unique.
      const proc::ctx_t *desktop = nullptr;
      bool ambiguous = false;
      for (const auto &app : apps) {
        if (!app.cmd.empty() || !app.detached.empty()) continue;
        const bool marked = app.default_id == "desktop";
        if (!marked && !(app.default_id.empty() && default_apps::names::is_known("desktop", app.name) &&
                         (app.image_path == "desktop" || app.image_path == "desktop.png"))) continue;
        if (!desktop || (marked && desktop->default_id.empty())) {
          desktop = &app;
          ambiguous = false;
        } else if (app.default_id == desktop->default_id) {
          ambiguous = true;
        }
      }
      if (!desktop || ambiguous) return {503, std::nullopt};
      // A colliding numeric ID must not launch a different entry from this snapshot.
      for (const auto &app : apps) {
        if (&app != desktop && app.id == desktop->id) return {503, std::nullopt};
      }
      requested = desktop->id;
    }
    int id {};
    if (requested->empty()) return {400, std::nullopt};
    const auto *last = requested->data() + requested->size();
    const auto [end, ec] = std::from_chars(requested->data(), last, id);
    if (ec != std::errc {} || end != last || id <= 0) return {400, std::nullopt};
    return {200, id};
  }
}  // namespace nvhttp::idle_resume
