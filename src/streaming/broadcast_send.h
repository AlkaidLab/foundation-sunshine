#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>

#include "src/platform/datagram_send.h"

namespace streaming {
  // Queue entries carry a registration ID, so a stale packet cannot resolve
  // to a different session even if the allocator reuses the same address.
  template <class Session>
  class live_broadcast_sessions_t {
  public:
    std::uint64_t
    add(const std::shared_ptr<Session> &session) {
      std::lock_guard lock(_mutex);
      const auto id = ++_last_id;
      _sessions.emplace(id, session);
      return id;
    }

    void
    remove(std::uint64_t id) {
      std::lock_guard lock(_mutex);
      _sessions.erase(id);
    }

    std::shared_ptr<Session>
    snapshot(std::uint64_t id) {
      std::lock_guard lock(_mutex);
      const auto it = _sessions.find(id);
      return it == _sessions.end() ? nullptr : it->second.lock();
    }

  private:
    std::mutex _mutex;
    std::uint64_t _last_id = 0;
    std::unordered_map<std::uint64_t, std::weak_ptr<Session>> _sessions;
  };

  // MS-WSASENDMSG-20261120 (Return value): would-block is a transient drop.
  template <class Sent, class Dropped, class Failed>
  void
  account_audio_datagram(bool sent, bool would_block, Sent record_sent, Dropped record_drop, Failed record_failure) {
    if (sent) {
      record_sent();
    }
    else if (would_block) {
      record_drop();
    }
    else {
      record_failure();
    }
  }

  struct video_batch_result_t {
    std::size_t sent = 0;
    std::size_t dropped_for_backpressure = 0;
  };

  // A paced batch already consumed its time slot. On local backpressure
  // discard the unsent tail instead of retrying it or building up a queue.
  template <class Active, class SendBatch, class SendPacket, class Submitted = decltype([](std::size_t, std::size_t) {})>
  video_batch_result_t
  submit_video_batch(platf::batched_send_info_t &batch, Active active, SendBatch send_batch, SendPacket send_packet, Submitted submitted = {}) {
    if (!active()) return {};
    batch.submitted_prefix = 0;
    batch.would_block = false;
    struct submission_state_t {
      Submitted &callback;
      std::size_t notified = 0;
    } state { submitted };
    // The observer is valid only during this synchronous call. A shallow copy
    // keeps its stack context out of the caller's reusable batch descriptor.
    auto request = batch;
    request.submission_context = &state;
    request.on_submitted = [](void *context, std::size_t first, std::size_t count) {
      auto &state = *static_cast<submission_state_t *>(context);
      state.callback(first, count);
      state.notified += count;
    };
    const bool complete = send_batch(request);
    batch.submitted_prefix = request.submitted_prefix;
    batch.would_block = request.would_block;
    const auto accepted = complete ? batch.block_count : batch.submitted_prefix;
    // Single-call backends (or an unreported accepted prefix) are accounted
    // at return. Never count a range already observed inside send_batch().
    if (accepted > state.notified) submitted(batch.block_offset + state.notified, accepted - state.notified);
    if (complete) return { accepted, 0 };
    video_batch_result_t result;
    result.sent = accepted;
    if (batch.would_block) return { result.sent, batch.block_count - result.sent };
    for (std::size_t i = batch.submitted_prefix; i < batch.block_count && active(); ++i) {
      const auto block = batch.block_offset + i;
      auto packet = platf::send_info_t {
        batch.headers ? batch.headers + block * batch.header_size : nullptr,
        batch.header_size,
        batch.buffer_for_payload_offset(block * batch.payload_size).buffer,
        batch.payload_size,
        batch.native_socket,
        batch.target_address,
        batch.target_port,
        batch.source_address,
      };
      if (send_packet(packet)) {
        ++result.sent;
        submitted(block, 1);
      }
      else if (packet.would_block) {
        result.dropped_for_backpressure = batch.block_count - i;
        break;
      }
    }
    return result;
  }
}  // namespace streaming
