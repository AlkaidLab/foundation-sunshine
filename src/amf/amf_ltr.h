/**
 * @file src/amf/amf_ltr.h
 * @brief Long-term reference selection for native AMF, owned by the encode thread.
 */
#pragma once

#include "src/video_recovery.h"

namespace amf {
  class ltr_state_t {
    struct slot_t {
      std::uint64_t frame = 0;
      bool confirmed = false;
    };

  public:
    explicit ltr_state_t(int count = 0):
        count(std::clamp(count, 0, 4)) {}

    bool
    enabled() const {
      return count > 0;
    }

    // Planning is read-only. Failed surface creation, property writes and
    // rejected inputs must not advance rotation or consume a recovery request.
    int
    mark(std::uint64_t frame, bool idr) const {
      if (!enabled()) return -1;
      if (idr) return 0;
      if (reference >= 0 || frame % 4 != 0) return -1;
      return rotation;
    }

    int
    pending_reference() const {
      return reference;
    }

    void
    submitted(std::uint64_t frame, bool idr, int marked) {
      last_submitted = frame;
      if (idr) {
        slots = {};
        reset_frame = frame;
        rotation = count > 1 ? 1 : 0;
      }
      else if (reference >= 0) {
        // AMF LTR_MODE_RESET_UNUSED removes anchors outside the forced mask.
        for (int i = 0; i < count; ++i) {
          if (i != reference) slots[i] = {};
        }
      }
      reference = -1;
      if (marked >= 0) {
        slots[marked] = { frame, false };
        if (!idr && count > 1 && ++rotation >= count) rotation = 1;
      }
    }

    void
    output(std::uint64_t frame, bool idr, int marked) {
      if (frame < reset_frame) return;
      const bool spontaneous = idr && frame > reset_frame;
      if (spontaneous) {
        // A driver-generated IDR can surface after newer inputs. Keep marks
        // submitted after it and never manufacture a slot for an unmarked IDR.
        reset_frame = frame;
        for (auto &slot : slots) {
          if (slot.frame < frame) slot = {};
        }
        if (reference >= 0 && !slots[reference].confirmed) reference = -1;
        rotation = count > 1 ? 1 : 0;
      }
      if (marked < 0 || marked >= count) return;
      auto &slot = slots[marked];
      // Only a matching output may confirm a mark. Invalidation or a newer
      // submission may already have removed or overwritten it.
      if (slot.frame == frame) {
        slot.confirmed = frame != reset_frame || idr;
      }
      else if (spontaneous && frame > discarded_through && slot.frame < frame) {
        // Some drivers mark their own keyframe without an input-side mark.
        slot = { frame, true };
      }
    }

    video::rfi_result_e
    invalidate(std::uint64_t first, std::uint64_t last) {
      using result = video::rfi_result_e;
      if (!enabled()) return result::ltr_disabled;
      if (last < first || first > last_submitted) return result::invalid_range;
      reference = -1;
      discarded_through = last_submitted;
      // The client discards even frames submitted after the reported loss.
      // Cancel unconfirmed marks too, so delayed output cannot revive them.
      for (int i = 0; i < count; ++i) {
        auto &slot = slots[i];
        if (slot.frame >= first && slot.frame <= last_submitted) slot = {};
        if (slot.confirmed && (reference < 0 || slot.frame > slots[reference].frame)) reference = i;
      }
      return reference < 0 ? result::no_anchor : result::recovery;
    }

  private:
    int count;
    std::array<slot_t, 4> slots {};
    std::uint64_t last_submitted = 0, reset_frame = 0, discarded_through = 0;
    int rotation = 0, reference = -1;
  };
}  // namespace amf
