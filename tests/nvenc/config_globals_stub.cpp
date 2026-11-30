/**
 * @file tests/nvenc/config_globals_stub.cpp
 * @brief Stand-in for the daemon's global configuration in the NVENC probe.
 *
 * `nvenc_base` reads a couple of fields of `config::sunshine` (log level) while building the
 * encoder. The probe has no config file loading, so the defaults of the struct are all it gets.
 */
#include "src/config.h"

namespace config {
  sunshine_t sunshine;
  // The platform encode device reads the negotiated NVENC settings from the global config.
  video_t video;
}
