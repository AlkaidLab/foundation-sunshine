/**
 * @file src/confighttp/ui_layout.h
 * @brief Host-side UI layout document routes of the Web UI server.
 */
#pragma once

#include "types.h"

namespace confighttp::ui_layout {
  void
  register_routes(https_server_t &server);
}  // namespace confighttp::ui_layout
