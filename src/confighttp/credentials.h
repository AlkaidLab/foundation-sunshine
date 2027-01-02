#pragma once

#include <mutex>

#include "src/config.h"

namespace confighttp {
  // Account changes reload username, password and salt together under this lock.
  inline std::mutex credentials_mutex;

  inline bool
  credentials_exist() {
    std::lock_guard lock(credentials_mutex);
    return !config::sunshine.username.empty() && !config::sunshine.password.empty();
  }

  inline bool
  has_username() {
    std::lock_guard lock(credentials_mutex);
    return !config::sunshine.username.empty();
  }
}  // namespace confighttp
