/**
 * @file src/mouse_mode_channel.h
 * @brief Latest-value bridge between the mouse-mode detector and the control stream.
 */
#pragma once

#include "mouse_mode_logic.h"
#include "streaming/mouse_mode_protocol.h"

#include <cstdint>
#include <optional>

namespace mouse_mode_channel {
  struct snapshot_t {
    std::uint64_t revision = 0;
    bool valid = false;
    streaming::mouse_mode_protocol::mode_e mode { streaming::mouse_mode_protocol::mode_e::absolute };
    streaming::mouse_mode_protocol::reason_e reason { streaming::mouse_mode_protocol::reason_e::desktop };
    mouse_mode::detail_reason_e detail { mouse_mode::detail_reason_e::desktop };
  };

  void
  set_session_enabled(std::uint32_t session_id, bool enabled);

  void
  remove_session(std::uint32_t session_id);

  bool
  active();

  void
  publish(streaming::mouse_mode_protocol::mode_e mode,
    streaming::mouse_mode_protocol::reason_e reason,
    mouse_mode::detail_reason_e detail);

  bool
  copy_latest(std::uint64_t known_revision, snapshot_t &out);

  class delivery_t {
  public:
    template <class Send>
    void
    send_pending(Send &&send) {
      snapshot_t hint;
      if (copy_latest(revision_, hint) && (sent_mode_ == hint.mode || send(hint))) {
        sent_mode_ = hint.mode;
        revision_ = hint.revision;
      }
    }

  private:
    std::uint64_t revision_ = 0;
    std::optional<mouse_mode::mode_e> sent_mode_;
  };
}  // namespace mouse_mode_channel
