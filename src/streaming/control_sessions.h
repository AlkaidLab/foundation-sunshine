/**
 * @file src/streaming/control_sessions.h
 * @brief The control broadcast's borrowed session list.
 */
#pragma once

#include <utility>
#include <vector>

#include "src/sync.h"

namespace streaming {
  template <class Session>
  class control_sessions_t: public sync_util::sync_t<std::vector<Session *>> {
  public:
    bool
    add(Session &session) {
      auto lock = this->lock();
      if (_closed) return false;
      this->raw.push_back(&session);
      return true;
    }

    // Detach the pointers before notifying joiners that they can release
    // their sessions. A reader can retain the broadcast after close().
    std::vector<Session *>
    close() {
      auto lock = this->lock();
      _closed = true;
      return std::exchange(this->raw, {});
    }

  private:
    bool _closed = false;
  };
}  // namespace streaming
