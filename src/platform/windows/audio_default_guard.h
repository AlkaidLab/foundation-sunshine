/**
 * @file src/platform/windows/audio_default_guard.h
 * @brief Keep the user's default audio endpoints when a virtual USB audio device arrives.
 *
 * Windows may promote a newly published USB audio endpoint to the default
 * device of its flow.  By default, virtual devices should not change the
 * defaults, so its owner records them before the attach and puts back any
 * default that moved onto the device afterwards.  The endpoint is recognised
 * by the hardware id in its instance id; a default the user changed to some
 * other device meanwhile is left alone.
 */
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
  #define NOMINMAX
#endif
#include <windows.h>

#include <mmdeviceapi.h>

#include <chrono>
#include <filesystem>
#include <initializer_list>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace platf::audio {

  struct default_endpoint {
    EDataFlow flow { eRender };
    ERole role { eConsole };
    std::wstring id;
  };

  /** No snapshot on even a partial enumeration failure. An empty set is a valid snapshot. */
  std::optional<std::set<std::wstring>>
  snapshot_capture_ids();

  /** A reused ID or a missing snapshot requires independent USB identity evidence. */
  inline bool
  matches_session_mic(const std::optional<std::set<std::wstring>> &before, const std::wstring &id, bool same_usb_device) {
    return !id.empty() && (same_usb_device || (before && !before->contains(id)));
  }

  std::wstring
  find_virtual_mic_endpoint(std::wstring_view adapter, const std::optional<std::set<std::wstring>> &before);

  // The device may be attached repeatedly within one session. Once another
  // input takes a role, reconnects must not claim that role again.
  struct capture_selection_t {
    // Baselines and manual overrides belong to the session. Only roles we
    // actually acquired belong to the current attachment.
    std::map<ERole, std::wstring> originals;
    std::set<ERole> overridden;
    std::set<ERole> acquired;

    // Confirm the endpoint after reading defaults. Windows can fall back to
    // the original input during unplug, without any user action.
    template <class Snapshot>
    void
    observe_defaults(const std::optional<std::vector<default_endpoint>> &current, const std::wstring &mic_id, Snapshot snapshot) {
      if (!current || mic_id.empty()) return;
      bool confirmed = false;
      for (const auto &active : *current) {
        if (active.flow != eCapture || !acquired.contains(active.role) || active.id.empty() || active.id == mic_id) continue;
        if (!confirmed) {
          const auto ids = snapshot();
          if (!ids || !ids->contains(mic_id)) return;
          confirmed = true;
        }
        overridden.insert(active.role);
        acquired.erase(active.role);
      }
    }

    struct plan_t {
      std::vector<default_endpoint> select;
      std::vector<default_endpoint> preserve;
    };

    // Missing roles are unknown, not evidence that the user switched them.
    plan_t
    plan(const std::optional<std::vector<default_endpoint>> &current) {
      acquired.clear();
      plan_t result;
      if (!current) return result;
      for (const auto &entry : *current) {
        if (entry.flow != eCapture || entry.id.empty()) continue;
        const auto original = originals.try_emplace(entry.role, entry.id).first;
        if (original->second != entry.id) overridden.insert(entry.role);
        auto &roles = overridden.contains(entry.role) ? result.preserve : result.select;
        roles.push_back(entry);
      }
      return result;
    }
  };

  /** Each role has its own original device. Never replace a subsequent manual selection. */
  template <class Current, class Set>
  bool
  switch_capture_defaults(const std::vector<default_endpoint> &original, const std::wstring &mic_id,
    bool restoring, Current current, Set set, std::set<ERole> *acquired = nullptr) {
    if (mic_id.empty()) return false;
    bool ok = true;
    for (const auto &saved : original) {
      if (saved.flow != eCapture || saved.id.empty() || saved.id == mic_id) continue;
      const auto &expected = restoring ? mic_id : saved.id;
      const auto active = current(saved.role);
      if (active.empty()) {
        ok = false;
        continue;
      }
      if (!restoring && active == mic_id) {
        // Windows can promote the endpoint before the first poll.
        if (acquired) acquired->insert(saved.role);
        continue;
      }
      if (active != expected) continue;
      if (!set(saved.role, restoring ? saved.id : mic_id)) {
        ok = false;
      }
      else if (!restoring && acquired) {
        acquired->insert(saved.role);
      }
    }
    return ok;
  }

  bool
  switch_capture_defaults(const std::vector<default_endpoint> &original, const std::wstring &mic_id, bool restoring, std::set<ERole> *acquired = nullptr);

  /** The six defaults (render and capture, three roles each) that exist now. */
  std::optional<std::vector<default_endpoint>>
  capture_default_endpoints();

  /**
   * Set a recorded default back when it is now one of our devices: an endpoint
   * is ours when its instance id, its friendly name or the friendly name of its
   * adapter contains one of `markers` (for example the product string; the
   * instance id of an endpoint is a software-device path and carries no USB
   * ids).  Returns true if any default was changed.
   */
  /** The ids of every active render and capture endpoint now. */
  std::set<std::wstring>
  capture_active_endpoint_ids();

  /** `existing`, when given, lists endpoints that were there before the lease: they are never taken back. */
  bool
  restore_default_endpoints(const std::vector<default_endpoint> &original, std::initializer_list<std::wstring_view> markers,
    const std::set<std::wstring> *existing = nullptr);

  /**
   * Restore after the endpoints of a new device have been published.  The
   * class driver publishes them after the attach has completed, so the check
   * repeats at the given delays.
   */
  void
  restore_default_endpoints_after_attach(const std::vector<default_endpoint> &original, std::initializer_list<std::wstring_view> markers,
    std::initializer_list<std::chrono::milliseconds> delays = { std::chrono::milliseconds(0), std::chrono::milliseconds(250), std::chrono::milliseconds(1000), std::chrono::milliseconds(2500), std::chrono::milliseconds(5000) },
    const std::set<std::wstring> *existing = nullptr);

  /** What the setup of one endpoint of the virtual pad found and did (see configure_pad_endpoints). */
  struct pad_endpoint_state_t {
    std::wstring id;
    std::wstring name;
    EDataFlow flow { eRender };
    bool first_time { false };  ///< this endpoint id was not seen before
    unsigned long speakers_before { 0 }, full_range_before { 0 }, speakers_after { 0 }, full_range_after { 0 };
    bool format_before_ok { false }, format_after_ok { false };
    float volume_before { -1.0f }, volume_after { -1.0f };
    bool mute_before { false }, mute_after { false };
    bool volume_written { false };
    bool configured_now { false };  ///< something was written this pass
    bool verified { false };  ///< every wanted value reads back
    std::string warning;
  };

  /**
   * Make the Windows endpoints of the virtual pad usable without a trip to the Sound control panel: for the render
   * endpoint the quadraphonic speaker mask (front left and right, surround left and right: 0x33) as both the
   * physical and the full-range configuration and the four-channel 48 kHz 16-bit device format, which is what
   * "Configure speakers" writes; for both render and capture the volume at 100 percent and unmuted, but only the
   * first time an endpoint id appears (a stable device keeps what the user set, and a zero or muted known device is
   * reported as a warning, not changed). Every value is read back. Endpoints are recognised by `marker` in the
   * adapter or friendly name. Safe to call repeatedly.
   */
  std::vector<pad_endpoint_state_t>
  configure_pad_endpoints(std::wstring_view marker, const std::filesystem::path &known_file);

  /** Names of endpoints that match `marker` and are not active now (left over from earlier attaches). */
  std::vector<std::wstring>
  list_stale_pad_endpoints(std::wstring_view marker);

  /**
   * Remove the phantom top-level USB devices (not present now) with `hardware_marker` in their instance id whose id
   * does not contain `keep_marker` (the stable serial prefix): the instances an earlier build created before the
   * device had a serial. Returns the instance ids removed.
   */
  std::vector<std::wstring>
  prune_phantom_pad_devices(std::wstring_view hardware_marker, std::wstring_view keep_marker);

}  // namespace platf::audio
