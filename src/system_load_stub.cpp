/**
 * @file src/system_load_stub.cpp
 * @brief System load sampling for platforms without a backend: reports nothing (Linux and Windows have real backends).
 */
#if !defined(_WIN32) && !defined(__linux__)

  #include "system_load.h"

namespace system_load {

  snapshot_t
  sample() {
    return {};
  }

}  // namespace system_load

#endif
