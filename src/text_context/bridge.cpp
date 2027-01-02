/**
 * @file src/text_context/bridge.cpp
 * @brief See text_context/bridge.h.
 */
#include "bridge.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <limits>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace text_context {
  namespace {
    using clock_t = std::chrono::steady_clock;
    constexpr auto kMatchWindow = std::chrono::milliseconds(1200);
    // Allow the GUI's 40 ms focus debounce and a second local POST. The
    // existing control-loop drain sends the fallback without another timer.
    constexpr auto kPaneGrace = std::chrono::milliseconds(100);
    constexpr auto kGuiAliveWindow = std::chrono::seconds(30);
    constexpr std::int32_t kHitSlopPx = 12;
    constexpr std::int64_t kDragSlopSquared = 24 * 24;
    constexpr std::size_t kMaxRecentCandidates = 128;
    constexpr std::size_t kMaxActiveTouchesPerSession = 16;
    constexpr auto kActiveTouchLifetime = std::chrono::seconds(30);

    constexpr std::uint16_t kFlagActive = 0x0001;
    constexpr std::uint16_t kFlagEditable = 0x0002;
    constexpr std::uint16_t kFlagPassword = 0x0004;
    constexpr std::uint16_t kFlagMultiline = 0x0008;
    constexpr std::uint16_t kFlagAnchorPoint = 0x0010;
    constexpr std::uint16_t kFlagElementRect = 0x0020;
    constexpr std::uint16_t kFlagCaretRect = 0x0040;
    constexpr std::uint16_t kFlagInputMatched = 0x0080;
    constexpr std::uint16_t kFlagPaneVisible = 0x0100;
    constexpr std::uint16_t kFlagAutoShow = 0x0200;

    struct pointer_key_t {
      session_id sid;
      std::uint32_t pointer_id;
      bool operator==(const pointer_key_t &) const = default;
    };

    struct pointer_key_hash_t {
      std::size_t operator()(const pointer_key_t &key) const {
        return std::hash<session_id> {}(key.sid) ^
               (std::hash<std::uint32_t> {}(key.pointer_id) << 1);
      }
    };

    struct candidate_t {
      session_id sid {};
      std::uint64_t token {};
      cause_e cause {cause_e::unknown};
      clock_t::time_point created {};
      std::int32_t down_x {};
      std::int32_t down_y {};
      std::int32_t screen_x {};
      std::int32_t screen_y {};
      std::int32_t capture_global_left {};
      std::int32_t capture_global_top {};
      std::uint32_t capture_width {};
      std::uint32_t capture_height {};
      bool moved {false};
      bool consumed {false};
    };

    struct session_state_t {
      std::uint64_t next_token {1};
      std::uint64_t next_activation {1};
      std::uint32_t next_revision {1};
    };

    struct active_context_t {
      std::uint64_t activation_id {};
      candidate_t candidate;
    };

    struct pending_pane_t {
      session_id sid;
      std::uint64_t token;
      clock_t::time_point matched_at;
      observation_t observation;
    };

    struct queued_msg_t {
      outbound_msg_t message;
      std::optional<std::uint64_t> closes_activation;
    };

    void put_u16(payload_t &out, std::size_t offset, std::uint16_t value) {
      out[offset] = static_cast<std::uint8_t>(value);
      out[offset + 1] = static_cast<std::uint8_t>(value >> 8);
    }

    void put_u32(payload_t &out, std::size_t offset, std::uint32_t value) {
      for (unsigned i = 0; i < 4; ++i) out[offset + i] = static_cast<std::uint8_t>(value >> (8 * i));
    }

    void put_i32(payload_t &out, std::size_t offset, std::int32_t value) {
      put_u32(out, offset, static_cast<std::uint32_t>(value));
    }

    void put_u64(payload_t &out, std::size_t offset, std::uint64_t value) {
      for (unsigned i = 0; i < 8; ++i) out[offset + i] = static_cast<std::uint8_t>(value >> (8 * i));
    }

    screen_rect_t to_capture_rect(const screen_rect_t &rect, const candidate_t &candidate);

    payload_t encode_payload(const candidate_t &candidate, const observation_t &observation,
                             std::uint16_t flags, std::uint32_t revision,
                             std::uint64_t activation_id) {
      payload_t payload(kWireSize, 0);
      payload[0] = kWireVersion;
      payload[1] = static_cast<std::uint8_t>(kWireSize);
      put_u16(payload, 2, flags);
      put_u32(payload, 4, revision);
      put_u64(payload, 8, activation_id);
      put_u64(payload, 16, candidate.token);
      payload[24] = static_cast<std::uint8_t>(observation.source);
      payload[25] = static_cast<std::uint8_t>(candidate.cause);
      put_i32(payload, 28, candidate.screen_x - candidate.capture_global_left);
      put_i32(payload, 32, candidate.screen_y - candidate.capture_global_top);
      if (observation.element_rect) {
        const auto rect = to_capture_rect(*observation.element_rect, candidate);
        put_i32(payload, 36, rect.left); put_i32(payload, 40, rect.top);
        put_i32(payload, 44, rect.right); put_i32(payload, 48, rect.bottom);
      }
      if (observation.caret_rect) {
        const auto rect = to_capture_rect(*observation.caret_rect, candidate);
        put_i32(payload, 52, rect.left); put_i32(payload, 56, rect.top);
        put_i32(payload, 60, rect.right); put_i32(payload, 64, rect.bottom);
      }
      put_u32(payload, 68, candidate.capture_width);
      put_u32(payload, 72, candidate.capture_height);
      return payload;
    }

    bool contains_with_slop(const screen_rect_t &rect, std::int32_t x, std::int32_t y) {
      return x >= rect.left - kHitSlopPx && x <= rect.right + kHitSlopPx &&
             y >= rect.top - kHitSlopPx && y <= rect.bottom + kHitSlopPx;
    }

    screen_rect_t to_capture_rect(const screen_rect_t &rect, const candidate_t &candidate) {
      return {
        rect.left - candidate.capture_global_left,
        rect.top - candidate.capture_global_top,
        rect.right - candidate.capture_global_left,
        rect.bottom - candidate.capture_global_top,
      };
    }
  }  // namespace

  struct bridge_t::impl_t {
    mutable std::mutex mu;
    std::unordered_map<session_id, session_state_t> sessions;
    std::atomic_bool input_tracking_active {false};
    std::unordered_map<pointer_key_t, candidate_t, pointer_key_hash_t> active_touches;
    std::unordered_map<session_id, candidate_t> active_mice;
    std::deque<candidate_t> recent;
    std::deque<queued_msg_t> outbox;
    // Windows has one foreground focus. Keep the context handed to the
    // sender distinct from a replacement that is still in the queue.
    std::optional<active_context_t> active_context;
    std::optional<active_context_t> dispatched_context;
    std::optional<observation_t> current_uia;
    std::optional<pending_pane_t> pending_pane;
    clock_t::time_point last_gui_alive {};
    bool agent_alive {false};
    bool observer_active {false};
    std::uint64_t gui_generation {0};
    std::string gui_agent_id;
    bool input_pane {false};
    bool uia {false};

    void queue_deactivation(const active_context_t &context) {
      const auto sid = context.candidate.sid;
      observation_t deactivation;
      deactivation.source = source_e::uia;
      outbox.push_back({
        {sid, encode_payload(context.candidate, deactivation, kFlagAnchorPoint | kFlagInputMatched,
                             sessions.at(sid).next_revision++, context.activation_id)},
        context.activation_id,
      });
    }
  };

  bridge_t &bridge_t::instance() {
    static bridge_t bridge;
    return bridge;
  }

  bridge_t::bridge_t(now_fn now): _now(std::move(now)), _impl(std::make_unique<impl_t>()) {}
  bridge_t::~bridge_t() = default;

  void bridge_t::session_started(session_id sid) {
    std::lock_guard lock(_impl->mu);
    if (_impl->sessions.try_emplace(sid).second) _impl->pending_pane.reset();
    _impl->input_tracking_active.store(true, std::memory_order_relaxed);
  }

  void bridge_t::session_stopped(session_id sid) {
    std::lock_guard lock(_impl->mu);
    _impl->sessions.erase(sid);
    _impl->pending_pane.reset();
    std::erase_if(_impl->active_touches, [sid](const auto &entry) { return entry.first.sid == sid; });
    _impl->active_mice.erase(sid);
    if (_impl->active_context && _impl->active_context->candidate.sid == sid) _impl->active_context.reset();
    if (_impl->dispatched_context && _impl->dispatched_context->candidate.sid == sid) _impl->dispatched_context.reset();
    std::erase_if(_impl->recent, [sid](const candidate_t &candidate) { return candidate.sid == sid; });
    std::erase_if(_impl->outbox, [sid](const queued_msg_t &msg) { return msg.message.target == sid; });
    if (_impl->sessions.empty()) {
      _impl->current_uia.reset();
    }
    _impl->input_tracking_active.store(!_impl->sessions.empty(), std::memory_order_relaxed);
  }

  bool bridge_t::input_tracking_active() const noexcept {
    return _impl->input_tracking_active.load(std::memory_order_relaxed);
  }

  void bridge_t::record_touch(session_id sid, std::uint8_t event_type, std::uint32_t pointer_id,
                              std::int32_t screen_x, std::int32_t screen_y,
                               std::int32_t capture_global_left, std::int32_t capture_global_top,
                              std::uint32_t capture_width, std::uint32_t capture_height) {
    // Moonlight touch event values: hover/hover-leave/down/up/move/cancel/cancel-all.
    constexpr std::uint8_t kDown = 1;
    constexpr std::uint8_t kUp = 2;
    constexpr std::uint8_t kMove = 3;
    constexpr std::uint8_t kCancel = 4;
    constexpr std::uint8_t kCancelAll = 7;
    if (!input_tracking_active()) return;
    std::lock_guard lock(_impl->mu);
    const auto now = _now();
    const pointer_key_t key {sid, pointer_id};
    if (event_type == kCancelAll) {
      std::erase_if(_impl->active_touches, [sid](const auto &entry) { return entry.first.sid == sid; });
      return;
    }
    if (event_type == kDown) {
      auto session = _impl->sessions.find(sid);
      if (session == _impl->sessions.end()) return;
      std::erase_if(_impl->active_touches, [now](const auto &entry) {
        return now - entry.second.created > kActiveTouchLifetime;
      });
      // A repeated down for the same pointer must not move its original hit
      // candidate or allocate another token.
      if (_impl->active_touches.find(key) != _impl->active_touches.end()) return;
      const auto session_touch_count = std::count_if(
        _impl->active_touches.begin(), _impl->active_touches.end(),
        [sid](const auto &entry) { return entry.first.sid == sid; });
      if (session_touch_count >= kMaxActiveTouchesPerSession) return;
      _impl->pending_pane.reset();
      _impl->active_touches.emplace(key, candidate_t {
        sid, session->second.next_token++, cause_e::remote_touch, now,
        screen_x, screen_y, screen_x, screen_y, capture_global_left, capture_global_top,
        capture_width, capture_height, false, false,
      });
      return;
    }
    auto it = _impl->active_touches.find(key);
    if (it == _impl->active_touches.end()) return;
    auto &candidate = it->second;
    candidate.screen_x = screen_x;
    candidate.screen_y = screen_y;
    const auto dx = static_cast<std::int64_t>(screen_x) - candidate.down_x;
    const auto dy = static_cast<std::int64_t>(screen_y) - candidate.down_y;
    candidate.moved |= dx * dx + dy * dy > kDragSlopSquared;
    if (event_type == kUp) {
      if (!candidate.moved && !candidate.consumed) {
        // The match window is measured from gesture completion so a long
        // press still gets its full post-up observation window.
        candidate.created = now;
        _impl->recent.push_back(candidate);
        if (_impl->recent.size() > kMaxRecentCandidates) _impl->recent.pop_front();
        // A click into an already-focused editor produces no fresh GUI
        // observation (no focus change), so correlate the completed gesture
        // against the last trusted UIA snapshot right away.
        if (_impl->current_uia && _impl->uia &&
            now - _impl->last_gui_alive < kGuiAliveWindow) {
          correlate_locked(*_impl->current_uia);
        }
      }
      _impl->active_touches.erase(it);
    }
    else if (event_type == kCancel) {
      _impl->active_touches.erase(it);
    }
    else if (event_type != kMove) {
      _impl->active_touches.erase(it);
    }
  }

  void bridge_t::record_mouse_button(session_id sid, bool release,
                                     std::int32_t screen_x, std::int32_t screen_y,
                                     std::int32_t capture_global_left, std::int32_t capture_global_top,
                                     std::uint32_t capture_width, std::uint32_t capture_height) {
    if (!input_tracking_active()) return;
    std::lock_guard lock(_impl->mu);
    if (!release) {
      auto session = _impl->sessions.find(sid);
      if (session == _impl->sessions.end()) return;
      _impl->pending_pane.reset();
      _impl->active_mice[sid] = candidate_t {
        sid, session->second.next_token++, cause_e::remote_mouse, _now(),
        screen_x, screen_y, screen_x, screen_y, capture_global_left, capture_global_top,
        capture_width, capture_height, false, false,
      };
    }
    else if (auto it = _impl->active_mice.find(sid); it != _impl->active_mice.end()) {
      auto &candidate = it->second;
      candidate.screen_x = screen_x;
      candidate.screen_y = screen_y;
      const auto dx = static_cast<std::int64_t>(screen_x) - candidate.down_x;
      const auto dy = static_cast<std::int64_t>(screen_y) - candidate.down_y;
      candidate.moved |= dx * dx + dy * dy > kDragSlopSquared;
      if (!candidate.moved && !candidate.consumed) {
        // Same as touch: window anchored at gesture completion, then
        // correlated against the last trusted UIA snapshot (see kUp above).
        candidate.created = _now();
        _impl->recent.push_back(candidate);
        if (_impl->recent.size() > kMaxRecentCandidates) _impl->recent.pop_front();
        if (_impl->current_uia && _impl->uia &&
            _now() - _impl->last_gui_alive < kGuiAliveWindow) {
          correlate_locked(*_impl->current_uia);
        }
      }
      _impl->active_mice.erase(it);
    }
  }

  void bridge_t::cancel_mouse(session_id sid) {
    if (!input_tracking_active()) return;
    std::lock_guard lock(_impl->mu);
    // Drop the in-flight candidate without finalizing it: a right-click or
    // scroll during a left-button gesture must never become a text activation.
    _impl->active_mice.erase(sid);
    _impl->pending_pane.reset();
  }

  bool bridge_t::observe(const observation_t &observation) {
    std::lock_guard lock(_impl->mu);
    if (observation.source != source_e::input_pane && observation.source != source_e::uia) {
      return false;
    }
    if (observation.generation != 0 &&
        (!_impl->observer_active || !_impl->agent_alive ||
         _now() - _impl->last_gui_alive >= kGuiAliveWindow ||
         (observation.source == source_e::input_pane && !_impl->input_pane) ||
         _impl->gui_generation != observation.generation ||
         (!_impl->gui_agent_id.empty() && observation.agent_id != _impl->gui_agent_id))) {
      return false;
    }
    // InputPane is an edge-triggered signal and must never be replayed. UIA is
    // level-triggered: cache its latest state so a click into an already-focused
    // editor can still be correlated without polling the HTTP endpoint.
    if (observation.source == source_e::uia) {
      _impl->current_uia = observation;
      // Match before retiring the reservation. A miss or deactivation
      // still cancels the fallback, so an old edge cannot reopen the IME.
      const bool matched = correlate_locked(observation);
      _impl->pending_pane.reset();
      return matched;
    }
    else if (!observation.pane_visible || !observation.auto_show) {
      _impl->pending_pane.reset();
      return false;
    }
    else if (_impl->pending_pane) {
      return false;
    }
    return correlate_locked(observation);
  }

  bool bridge_t::correlate_locked(const observation_t &observation, bool flushing_pane) {
    const auto now = _now();
    const bool is_uia_deactivation = observation.source == source_e::uia &&
                                     (!observation.active || !observation.editable);
    // Only the reserved touch keeps its original match time until drain.
    // UIA must still hit the editor, and other gestures age normally.
    const auto &pane = _impl->pending_pane;
    auto expired = [&](const candidate_t &candidate) {
      const bool reserved = pane && !is_uia_deactivation &&
                            pane->sid == candidate.sid && pane->token == candidate.token &&
                            pane->observation.generation == observation.generation &&
                            pane->observation.agent_id == observation.agent_id &&
                            now - pane->matched_at <= kMatchWindow;
      return (reserved ? pane->matched_at : now) - candidate.created > kMatchWindow;
    };
    while (!_impl->recent.empty() && expired(_impl->recent.front())) {
      _impl->recent.pop_front();
    }

    candidate_t *match = nullptr;
    std::optional<session_id> matched_session;
    bool ambiguous_session = false;
    auto eligible = [&](candidate_t &candidate) {
      if (candidate.consumed || candidate.moved || expired(candidate) ||
          _impl->sessions.find(candidate.sid) == _impl->sessions.end()) return false;
      if (observation.source == source_e::input_pane && candidate.cause != cause_e::remote_touch) return false;
      if (observation.source == source_e::uia) {
        if (is_uia_deactivation) {
          return _impl->active_context && _impl->active_context->candidate.sid == candidate.sid;
        }
        if (!observation.active || !observation.editable || !observation.element_rect ||
            !contains_with_slop(*observation.element_rect, candidate.screen_x, candidate.screen_y)) return false;
      }
      return true;
    };
    auto consider = [&](candidate_t &candidate) {
      if (!eligible(candidate)) return;
      if (matched_session && *matched_session != candidate.sid) {
        ambiguous_session = true;
        return;
      }
      matched_session = candidate.sid;
      // The deque records completion order even for two ups in one clock tick.
      match = &candidate;
    };
    // Only completed gestures are eligible. In-flight touches/mice are not
    // scanned: an observation between down and a later move/cancel would
    // otherwise consume a candidate that the gesture can no longer retract.
    for (auto &candidate : _impl->recent) {
      consider(candidate);
    }
    if (!match || ambiguous_session) return false;

    if (observation.source == source_e::input_pane) {
      // Without geometry an edge can only belong to the latest completed
      // touch. Never fall through to an older tap after a UIA cache hit.
      if (match != &_impl->recent.back() || !_impl->active_touches.empty() ||
          !_impl->active_mice.empty()) return false;
      if (!flushing_pane && _impl->uia) {
        _impl->pending_pane = pending_pane_t {match->sid, match->token, now, observation};
        return true;
      }
    }

    // A transient UIA focus gap may be observed while focus moves between two
    // editors. Keep the candidate available after a deactivation so the final
    // editable observation from the same click can establish a new activation.
    if (!is_uia_deactivation) {
      // A later activation supersedes earlier unmatched taps in this
      // session. Otherwise a late detail or caret change can activate the
      // same field again using an older token after the fallback was sent.
      for (auto &candidate : _impl->recent) {
        if (candidate.sid == match->sid) candidate.consumed = true;
        if (&candidate == match) break;
      }
    }
    std::uint16_t flags = kFlagAnchorPoint | kFlagInputMatched;
    if (observation.active || observation.source == source_e::input_pane) flags |= kFlagActive;
    if (observation.editable || observation.source == source_e::input_pane) flags |= kFlagEditable;
    if (observation.password) flags |= kFlagPassword;
    if (observation.multiline) flags |= kFlagMultiline;
    if (observation.pane_visible) flags |= kFlagPaneVisible;
    if (observation.auto_show) flags |= kFlagAutoShow;
    if (observation.element_rect && observation.element_rect->valid()) flags |= kFlagElementRect;
    if (observation.caret_rect && observation.caret_rect->valid()) flags |= kFlagCaretRect;

    auto &active = _impl->active_context;
    auto &session = _impl->sessions.at(match->sid);
    std::uint64_t activation_id;
    if (is_uia_deactivation) {
      activation_id = active->activation_id;
      active.reset();
    }
    else {
      activation_id = session.next_activation++;
      if (active && active->candidate.sid != match->sid) {
        _impl->queue_deactivation(*active);
      }
      active = active_context_t {activation_id, *match};
    }

    _impl->outbox.push_back({
      {match->sid, encode_payload(*match, observation, flags, session.next_revision++, activation_id)},
      is_uia_deactivation ? std::optional {activation_id} : std::nullopt,
    });
    return true;
  }

  void bridge_t::drain_outbound(std::deque<outbound_msg_t> &out) {
    std::lock_guard lock(_impl->mu);
    const auto now = _now();
    if (_impl->pending_pane && now - _impl->pending_pane->matched_at >= kPaneGrace) {
      const auto &pane = *_impl->pending_pane;
      if (now - pane.matched_at <= kMatchWindow &&
          !_impl->recent.empty() && _impl->recent.back().sid == pane.sid &&
          _impl->recent.back().token == pane.token && _impl->observer_active &&
          _impl->agent_alive && now - _impl->last_gui_alive < kGuiAliveWindow) {
        correlate_locked(pane.observation, true);
      }
      _impl->pending_pane.reset();
    }
    for (auto &queued : _impl->outbox) out.push_back(std::move(queued.message));
    _impl->dispatched_context = _impl->active_context;
    _impl->outbox.clear();
  }

  void bridge_t::notify_gui_alive(bool input_pane, bool uia, bool agent_present,
                                  bool observer_active, std::uint64_t generation,
                                  std::string_view agent_id) {
    std::lock_guard lock(_impl->mu);
    if (agent_id.empty() || generation == 0) return;
    const auto now = _now();
    const bool current_agent_alive = _impl->agent_alive &&
                                     now - _impl->last_gui_alive < kGuiAliveWindow;
    const bool different_agent_instance = _impl->gui_agent_id != agent_id;
    const bool new_agent_instance = different_agent_instance &&
                                    (_impl->gui_agent_id.empty() || !current_agent_alive);
    if (different_agent_instance && !new_agent_instance) {
      // A delayed request from a previous GUI process must not take ownership
      // back from the currently registered agent.
      return;
    }
    if (new_agent_instance) {
      _impl->gui_agent_id = std::string {agent_id};
      _impl->gui_generation = 0;
      _impl->observer_active = false;
      _impl->current_uia.reset();
    }
    // A delayed capability update from an older observer generation must not
    // turn off the currently active observer. The agent id separates GUI
    // process restarts, where the local generation counter starts over.
    if (!new_agent_instance && generation < _impl->gui_generation) {
      return;
    }
    const bool generation_changed = _impl->gui_generation != 0 &&
                                    generation != _impl->gui_generation;
    const bool observer_changed = new_agent_instance || generation_changed || !current_agent_alive ||
                                  !_impl->observer_active || !agent_present || !observer_active;
    if (observer_changed) {
      // A new observer cannot attribute its initial focus to a previous
      // observer's input. Keep session sequence counters monotonic.
      _impl->recent.clear();
      _impl->active_touches.clear();
      _impl->active_mice.clear();
      // A reset cannot retract a dispatched activation. Keep its queued
      // close, or retain the context for a later blur or session transfer.
      const auto &dispatched = _impl->dispatched_context;
      const bool close_pending = dispatched && std::any_of(_impl->outbox.begin(), _impl->outbox.end(), [&](const queued_msg_t &queued) {
        return queued.message.target == dispatched->candidate.sid && queued.closes_activation.has_value();
      });
      std::erase_if(_impl->outbox, [&](const queued_msg_t &queued) {
        return !dispatched || queued.message.target != dispatched->candidate.sid ||
               queued.closes_activation != dispatched->activation_id;
      });
      if (close_pending && _impl->outbox.empty()) {
        // The queued close targeted an undelivered replacement. Close the
        // activation the client actually received instead.
        _impl->queue_deactivation(*dispatched);
      }
      _impl->active_context = _impl->outbox.empty() ? dispatched : std::nullopt;
    }
    if (observer_changed || !input_pane || !uia) _impl->pending_pane.reset();
    // A cached focused rectangle belongs to a specific GUI instance and only
    // stays trustworthy while that instance keeps heartbeating. Drop it when
    // UIA is reported unavailable or the previous heartbeat already expired
    // (GUI restart): a fresh instance may report a different focused element.
    if (observer_changed || !uia || !_impl->uia) {
      _impl->current_uia.reset();
    }
    _impl->last_gui_alive = now;
    _impl->agent_alive = agent_present;
    _impl->observer_active = observer_active;
    _impl->gui_generation = generation;
    _impl->input_pane = input_pane;
    _impl->uia = uia;
  }

  bool bridge_t::gui_alive() const {
    std::lock_guard lock(_impl->mu);
    return _impl->agent_alive && _now() - _impl->last_gui_alive < kGuiAliveWindow;
  }

  bool bridge_t::input_pane_available() const {
    std::lock_guard lock(_impl->mu);
    return _impl->input_pane && _now() - _impl->last_gui_alive < kGuiAliveWindow;
  }

  bool bridge_t::uia_available() const {
    std::lock_guard lock(_impl->mu);
    return _impl->uia && _now() - _impl->last_gui_alive < kGuiAliveWindow;
  }
}  // namespace text_context
