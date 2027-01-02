/**
 * @file src/audio_sink_switch.h
 * @brief Switch and restore the host default playback sink at stream start,
 *        on runtime host-playback toggles, and at stream end. Kept apart from
 *        platform audio APIs so both directions and restoration can be tested
 *        with a fake control.
 */
#pragma once

#include <string>

namespace audio_sink_switch {
  /**
   * @brief Apply the desired default playback sink for the current host-audio state.
   * @tparam Control Anything with `set_sink(const std::string &)`,
   *         `restore_sink_if_assigned(const std::string &)`, and
   *         `has_assigned_sink()`: `platf::audio_control_t` or a test fake.
   *         `restore_sink_if_assigned()` returns false only when the caller must assign the sink
   *         itself; a restore that waits for the original device to return is reported as true with
   *         `has_assigned_sink()` still set.
   * @param control Audio control backend.
   * @param host_sink Original default host playback sink (`ctx.sink.host`).
   * @param target_sink Desired default sink (`host_sink` when playing on host,
   *        or the virtual sink when host playback is muted).
   * @param keep_sink_default Whether `config::audio.keep_sink_default` is enabled.
   * @param restore_sink Tracks whether the default sink is currently replaced away
   *        from `host_sink`.
   * @return True when capture may continue; false when switching away from
   *         `host_sink` failed.
   */
  template <class Control>
  bool
  apply_target_sink(Control &control,
    const std::string &host_sink,
    const std::string &target_sink,
    bool keep_sink_default,
    bool &restore_sink) {
    if (host_sink != target_sink) {
      if (control.has_assigned_sink() && !host_sink.empty()) {
        // Restore any prior host-sink assignment first so a subsequent
        // set_sink() records the pre-stream default roles instead of the
        // sink assigned by Sunshine.
        if (control.restore_sink_if_assigned(host_sink)) {
          restore_sink = false;
        }
      }
      if (control.set_sink(target_sink) != 0) {
        return false;
      }
      restore_sink = true;
      return true;
    }

    bool set_called = false;
    if (restore_sink || control.has_assigned_sink()) {
      if (!host_sink.empty()) {
        if (control.restore_sink_if_assigned(host_sink)) {
          restore_sink = false;
        }
        else if (restore_sink) {
          const int sink_status = control.set_sink(host_sink);
          set_called = true;
          if (sink_status == 0) {
            restore_sink = false;
          }
        }
      }
      else {
        restore_sink = false;
      }
    }

    // keep_sink_default keeps the sink selected against user changes. An assignment still waiting for
    // its device is taken over as well: set_sink() carries its original over to the new assignment and
    // ends the retry, which must not move the default away from what the stream captures.
    if (!set_called && !target_sink.empty() && (keep_sink_default || control.has_assigned_sink())) {
      (void) control.set_sink(target_sink);
    }
    return true;
  }

  /**
   * @brief Restore the original host sink when the audio context stops.
   * @return True when the restore was attempted and the platform is still waiting for the original
   *         device (its display is off, it is unplugged). The control then has to outlive the stream
   *         so it can finish the restore when the device returns.
   */
  template <class Control>
  bool
  restore_on_stop(Control &control,
    const std::string &host_sink,
    const std::string &configured_sink,
    bool &restore_sink) {
    // Sunshine holds an assignment, whether the default was moved away from the host sink or kept on
    // it: the original comes back now, or the assignment waits for its device.
    if (!restore_sink && !control.has_assigned_sink()) {
      return false;
    }

    const std::string &sink = host_sink.empty() ? configured_sink : host_sink;
    if (!sink.empty()) {
      if (!control.restore_sink_if_assigned(sink)) {
        if (restore_sink) {
          control.set_sink(sink);
        }
      }
    }
    restore_sink = false;
    return control.has_assigned_sink();
  }
}  // namespace audio_sink_switch
