#pragma once

#include <atomic>

namespace streaming {
  enum class cancel_e : unsigned {
    auto_keep = 1,
    auto_terminate = 2,
    tray = 4,
    client = 8,
  };

  // Only the first request posts an RTSP task. Preserve the source so a
  // tray request never inherits permission to close a standalone Panel app.
  class global_cancel_t {
  public:
    bool
    submit(cancel_e request) {
      return state.fetch_or(static_cast<unsigned>(request)) == 0;
    }

    bool
    unconditional() const {
      return is_manual(merged(state.load()));
    }

    cancel_e
    finish() {
      return merged(state.exchange(0));
    }

    static bool
    is_manual(cancel_e request) {
      return request == cancel_e::tray || request == cancel_e::client;
    }

    static bool
    retry_skipped(cancel_e initial, cancel_e final_request) {
      return !is_manual(initial) && is_manual(final_request);
    }

  private:
    static cancel_e
    merged(unsigned flags) {
      if (flags & static_cast<unsigned>(cancel_e::client)) return cancel_e::client;
      if (flags & static_cast<unsigned>(cancel_e::tray)) return cancel_e::tray;
      if (flags & static_cast<unsigned>(cancel_e::auto_terminate)) return cancel_e::auto_terminate;
      return cancel_e::auto_keep;
    }

    std::atomic<unsigned> state { 0 };
  };
}  // namespace streaming
