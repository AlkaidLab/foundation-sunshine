/**
 * @file tests/unit/test_text_context_bridge.cpp
 * @brief Correlation and wire-format tests for remote text context.
 */

#include <chrono>
#include <cstdint>
#include <deque>

#include "../tests_common.h"
#include "src/text_context/bridge.h"

namespace text_context {
  // Each timed case owns its clock and bridge. No process-wide clock override.
  struct timed_bridge_t {
    std::chrono::steady_clock::time_point now {};
    bridge_t bridge {[this] { return now; }};
  };
}  // namespace text_context

namespace {
  std::uint16_t read_u16(const text_context::payload_t &bytes, std::size_t offset) {
    return static_cast<std::uint16_t>(bytes[offset]) |
           (static_cast<std::uint16_t>(bytes[offset + 1]) << 8);
  }

  std::uint32_t read_u32(const text_context::payload_t &bytes, std::size_t offset) {
    return static_cast<std::uint32_t>(bytes[offset]) |
           (static_cast<std::uint32_t>(bytes[offset + 1]) << 8) |
           (static_cast<std::uint32_t>(bytes[offset + 2]) << 16) |
           (static_cast<std::uint32_t>(bytes[offset + 3]) << 24);
  }


  std::uint64_t read_u64(const text_context::payload_t &bytes, std::size_t offset) {
    std::uint64_t value = 0;
    for (unsigned i = 0; i < 8; ++i) value |= static_cast<std::uint64_t>(bytes[offset + i]) << (8 * i);
    return value;
  }
}

TEST(TextContextBridge, AgentPresenceDoesNotRequireObserverCapability) {
  auto &bridge = text_context::bridge_t::instance();

  bridge.notify_gui_alive(false, false, true, false, 1, "test-agent");
  EXPECT_TRUE(bridge.gui_alive());
  EXPECT_FALSE(bridge.input_pane_available());
  EXPECT_FALSE(bridge.uia_available());

  bridge.notify_gui_alive(false, false, false, false, 1, "test-agent");
  EXPECT_FALSE(bridge.gui_alive());
}

TEST(TextContextBridge, RejectsStaleObserverGeneration) {
  constexpr text_context::session_id sid = 0x5445585447454e31ULL;
  auto &bridge = text_context::bridge_t::instance();
  bridge.notify_gui_alive(false, true, true, true, 2, "agent-a");
  bridge.session_started(sid);
  bridge.record_mouse_button(sid, false, 200, 180, 0, 0, 1920, 1080);
  bridge.record_mouse_button(sid, true, 200, 180, 0, 0, 1920, 1080);

  text_context::observation_t stale;
  stale.agent_id = "agent-a";
  stale.generation = 1;
  stale.source = text_context::source_e::uia;
  stale.active = true;
  stale.editable = true;
  stale.element_rect = text_context::screen_rect_t {100, 100, 300, 250};
  EXPECT_FALSE(bridge.observe(stale));

  stale.generation = 2;
  EXPECT_TRUE(bridge.observe(stale));
  bridge.session_stopped(sid);
  bridge.notify_gui_alive(false, false, false, false, 2, "agent-a");
}

TEST(TextContextBridge, UiaRequiresEditableHitAndEncodesCaptureCoordinates) {
  constexpr text_context::session_id sid = 0x54455854554941ULL;
  auto &bridge = text_context::bridge_t::instance();
  bridge.session_started(sid);
  bridge.record_mouse_button(sid, false, 250, 180, 100, 50, 1920, 1080);
  bridge.record_mouse_button(sid, true, 250, 180, 100, 50, 1920, 1080);

  text_context::observation_t miss;
  miss.source = text_context::source_e::uia;
  miss.active = true;
  miss.editable = true;
  miss.element_rect = text_context::screen_rect_t {300, 300, 500, 400};
  EXPECT_FALSE(bridge.observe(miss));

  auto hit = miss;
  hit.password = true;
  hit.element_rect = text_context::screen_rect_t {200, 150, 500, 220};
  hit.caret_rect = text_context::screen_rect_t {240, 170, 241, 190};
  ASSERT_TRUE(bridge.observe(hit));

  std::deque<text_context::outbound_msg_t> messages;
  bridge.drain_outbound(messages);
  ASSERT_EQ(messages.size(), 1);
  const auto &message = messages.front();
  ASSERT_EQ(message.target, sid);
  ASSERT_EQ(message.bytes.size(), text_context::kWireSize);
  EXPECT_EQ(message.bytes[0], text_context::kWireVersion);
  EXPECT_EQ(message.bytes[1], text_context::kWireSize);
  EXPECT_EQ(message.bytes[24], static_cast<std::uint8_t>(text_context::source_e::uia));
  EXPECT_EQ(message.bytes[25], static_cast<std::uint8_t>(text_context::cause_e::remote_mouse));
  EXPECT_EQ(read_u32(message.bytes, 28), 150u);
  EXPECT_EQ(read_u32(message.bytes, 32), 130u);
  EXPECT_EQ(read_u32(message.bytes, 36), 100u);
  EXPECT_EQ(read_u32(message.bytes, 40), 100u);
  EXPECT_NE(read_u16(message.bytes, 2) & 0x0040, 0);
  EXPECT_EQ(read_u32(message.bytes, 52), 140u);
  EXPECT_EQ(read_u32(message.bytes, 56), 120u);
  EXPECT_EQ(read_u32(message.bytes, 68), 1920u);
  EXPECT_EQ(read_u32(message.bytes, 72), 1080u);

  bridge.session_stopped(sid);
}

TEST(TextContextBridge, ExtendedDesktopUsesGlobalScreenCoordinatesForTouch) {
  constexpr text_context::session_id sid = 0x544558544c454654ULL;
  auto &bridge = text_context::bridge_t::instance();
  bridge.notify_gui_alive(false, false, false, false, 1, "extended-desktop-test");
  bridge.session_started(sid);

  // The selected display starts at x=-2560 in the global desktop. The
  // bridge receives global coordinates and encodes display-local positions.
  bridge.record_touch(sid, 1, 3, -2400, 200, -2560, 0, 2560, 1440);
  bridge.record_touch(sid, 2, 3, -2400, 200, -2560, 0, 2560, 1440);

  text_context::observation_t observation;
  observation.source = text_context::source_e::uia;
  observation.active = true;
  observation.editable = true;
  observation.element_rect = text_context::screen_rect_t {-2500, 100, -2300, 300};
  observation.caret_rect = text_context::screen_rect_t {-2401, 180, -2400, 210};
  ASSERT_TRUE(bridge.observe(observation));

  std::deque<text_context::outbound_msg_t> messages;
  bridge.drain_outbound(messages);
  ASSERT_EQ(messages.size(), 1);
  EXPECT_EQ(read_u32(messages.front().bytes, 28), 160u);
  EXPECT_EQ(read_u32(messages.front().bytes, 32), 200u);
  EXPECT_EQ(read_u32(messages.front().bytes, 36), 60u);
  EXPECT_EQ(read_u32(messages.front().bytes, 40), 100u);
  EXPECT_EQ(read_u32(messages.front().bytes, 44), 260u);
  EXPECT_EQ(read_u32(messages.front().bytes, 48), 300u);

  bridge.session_stopped(sid);
}

TEST(TextContextBridge, MouseAndTouchUseTheSameGlobalCoordinateFrameAboveDesktop) {
  constexpr text_context::session_id touch_sid = 0x5445585447555054ULL;
  constexpr text_context::session_id mouse_sid = 0x544558544755504dULL;
  auto &bridge = text_context::bridge_t::instance();
  constexpr std::int32_t global_x = 200;
  constexpr std::int32_t global_y = -1300;
  constexpr std::int32_t display_left = 0;
  constexpr std::int32_t display_top = -1440;
  bridge.notify_gui_alive(false, false, false, false, 1, "global-coordinate-test");

  text_context::observation_t observation;
  observation.source = text_context::source_e::uia;
  observation.active = true;
  observation.editable = true;
  observation.element_rect = text_context::screen_rect_t {100, -1350, 400, -1100};

  bridge.session_started(touch_sid);
  bridge.record_touch(touch_sid, 1, 4, global_x, global_y, display_left, display_top, 1920, 1440);
  bridge.record_touch(touch_sid, 2, 4, global_x, global_y, display_left, display_top, 1920, 1440);
  ASSERT_TRUE(bridge.observe(observation));

  std::deque<text_context::outbound_msg_t> touch_messages;
  bridge.drain_outbound(touch_messages);
  ASSERT_EQ(touch_messages.size(), 1);

  bridge.session_started(mouse_sid);
  bridge.record_mouse_button(mouse_sid, false, global_x, global_y, display_left, display_top, 1920, 1440);
  bridge.record_mouse_button(mouse_sid, true, global_x, global_y, display_left, display_top, 1920, 1440);
  ASSERT_TRUE(bridge.observe(observation));

  std::deque<text_context::outbound_msg_t> mouse_messages;
  bridge.drain_outbound(mouse_messages);
  ASSERT_EQ(mouse_messages.size(), 2);
  ASSERT_EQ(mouse_messages.back().target, mouse_sid);
  EXPECT_EQ(read_u32(touch_messages.front().bytes, 28), 200u);
  EXPECT_EQ(read_u32(touch_messages.front().bytes, 32), 140u);
  EXPECT_EQ(read_u32(mouse_messages.back().bytes, 28), 200u);
  EXPECT_EQ(read_u32(mouse_messages.back().bytes, 32), 140u);
  EXPECT_EQ(read_u32(touch_messages.front().bytes, 28), read_u32(mouse_messages.back().bytes, 28));
  EXPECT_EQ(read_u32(touch_messages.front().bytes, 32), read_u32(mouse_messages.back().bytes, 32));

  bridge.session_stopped(touch_sid);
  bridge.session_stopped(mouse_sid);
}

TEST(TextContextBridge, InputPaneRequiresRemoteTouchAutoShowTransition) {
  constexpr text_context::session_id sid = 0x5445585450414e45ULL;
  auto &bridge = text_context::bridge_t::instance();
  bridge.session_started(sid);
  bridge.record_touch(sid, 1, 7, 300, 400, 0, 0, 1280, 720);
  bridge.record_touch(sid, 2, 7, 300, 400, 0, 0, 1280, 720);

  text_context::observation_t pane;
  pane.source = text_context::source_e::input_pane;
  pane.active = true;
  pane.editable = true;
  pane.pane_visible = true;
  EXPECT_FALSE(bridge.observe(pane));

  pane.auto_show = true;
  EXPECT_TRUE(bridge.observe(pane));
  bridge.session_stopped(sid);
}

TEST(TextContextBridge, UiaRoutesToTheSessionWhoseInputHitTheElement) {
  constexpr text_context::session_id sid_a = 0x544558544d554c41ULL;
  constexpr text_context::session_id sid_b = 0x544558544d554c42ULL;
  auto &bridge = text_context::bridge_t::instance();
  bridge.session_started(sid_a);
  bridge.session_started(sid_b);
  bridge.record_touch(sid_a, 1, 1, 110, 120, 0, 0, 1920, 1080);
  bridge.record_touch(sid_a, 2, 1, 110, 120, 0, 0, 1920, 1080);
  bridge.record_touch(sid_b, 1, 2, 710, 720, 0, 0, 1280, 720);
  bridge.record_touch(sid_b, 2, 2, 710, 720, 0, 0, 1280, 720);

  text_context::observation_t observation;
  observation.source = text_context::source_e::uia;
  observation.active = true;
  observation.editable = true;
  observation.element_rect = text_context::screen_rect_t {100, 100, 300, 200};
  ASSERT_TRUE(bridge.observe(observation));
  EXPECT_FALSE(bridge.observe(observation));

  std::deque<text_context::outbound_msg_t> messages;
  bridge.drain_outbound(messages);
  ASSERT_EQ(messages.size(), 1);
  EXPECT_EQ(messages.front().target, sid_a);
  EXPECT_EQ(messages.front().bytes[25], static_cast<std::uint8_t>(text_context::cause_e::remote_touch));

  bridge.session_stopped(sid_a);
  bridge.session_stopped(sid_b);
}

TEST(TextContextBridge, UiaRejectsOverlappingCandidatesFromDifferentSessions) {
  constexpr text_context::session_id sid_a = 0x54455854414d4241ULL;
  constexpr text_context::session_id sid_b = 0x54455854414d4242ULL;
  auto &bridge = text_context::bridge_t::instance();
  bridge.session_started(sid_a);
  bridge.session_started(sid_b);
  bridge.record_touch(sid_a, 1, 1, 200, 150, 0, 0, 1920, 1080);
  bridge.record_touch(sid_b, 1, 2, 200, 150, 0, 0, 1920, 1080);

  text_context::observation_t observation;
  observation.source = text_context::source_e::uia;
  observation.active = true;
  observation.editable = true;
  observation.password = true;
  observation.element_rect = text_context::screen_rect_t {100, 100, 300, 200};
  EXPECT_FALSE(bridge.observe(observation));

  std::deque<text_context::outbound_msg_t> messages;
  bridge.drain_outbound(messages);
  EXPECT_TRUE(messages.empty());

  bridge.record_touch(sid_a, 2, 1, 200, 150, 0, 0, 1920, 1080);
  bridge.record_touch(sid_b, 2, 2, 200, 150, 0, 0, 1920, 1080);
  bridge.session_stopped(sid_a);
  bridge.session_stopped(sid_b);
}

TEST(TextContextBridge, SequenceCountersAreIndependentPerSession) {
  constexpr text_context::session_id sid_a = 0x5445585453455141ULL;
  constexpr text_context::session_id sid_b = 0x5445585453455142ULL;
  auto &bridge = text_context::bridge_t::instance();
  bridge.session_started(sid_a);
  bridge.session_started(sid_b);

  text_context::observation_t observation;
  observation.source = text_context::source_e::uia;
  observation.active = true;
  observation.editable = true;
  observation.element_rect = text_context::screen_rect_t {50, 50, 150, 150};

  bridge.record_mouse_button(sid_a, false, 100, 100, 0, 0, 1920, 1080);
  bridge.record_mouse_button(sid_a, true, 100, 100, 0, 0, 1920, 1080);
  ASSERT_TRUE(bridge.observe(observation));

  std::deque<text_context::outbound_msg_t> messages;
  bridge.drain_outbound(messages);
  ASSERT_EQ(messages.size(), 1);
  EXPECT_EQ(read_u32(messages.front().bytes, 4), 1u);
  EXPECT_EQ(read_u64(messages.front().bytes, 8), 1u);
  EXPECT_EQ(read_u64(messages.front().bytes, 16), 1u);
  bridge.session_stopped(sid_a);

  bridge.record_mouse_button(sid_b, false, 100, 100, 0, 0, 1920, 1080);
  bridge.record_mouse_button(sid_b, true, 100, 100, 0, 0, 1920, 1080);
  ASSERT_TRUE(bridge.observe(observation));

  messages.clear();
  bridge.drain_outbound(messages);
  ASSERT_EQ(messages.size(), 1);
  EXPECT_EQ(read_u32(messages.front().bytes, 4), 1u);
  EXPECT_EQ(read_u64(messages.front().bytes, 8), 1u);
  EXPECT_EQ(read_u64(messages.front().bytes, 16), 1u);

  bridge.session_stopped(sid_b);
}

TEST(TextContextBridge, FocusTransferDeactivatesThePreviousSession) {
  constexpr text_context::session_id sid_a = 0x5445585453574954ULL;
  constexpr text_context::session_id sid_b = 0x5445585453574955ULL;
  auto &bridge = text_context::bridge_t::instance();
  bridge.session_started(sid_a);
  bridge.session_started(sid_b);

  text_context::observation_t first;
  first.source = text_context::source_e::uia;
  first.active = true;
  first.editable = true;
  first.element_rect = text_context::screen_rect_t {50, 50, 150, 150};
  bridge.record_mouse_button(sid_a, false, 100, 100, 0, 0, 1920, 1080);
  bridge.record_mouse_button(sid_a, true, 100, 100, 0, 0, 1920, 1080);
  ASSERT_TRUE(bridge.observe(first));

  std::deque<text_context::outbound_msg_t> messages;
  bridge.drain_outbound(messages);
  ASSERT_EQ(messages.size(), 1);
  const auto first_activation = read_u64(messages.front().bytes, 8);
  messages.clear();

  auto second = first;
  second.element_rect = text_context::screen_rect_t {450, 450, 550, 550};
  bridge.record_mouse_button(sid_b, false, 500, 500, 0, 0, 1920, 1080);
  bridge.record_mouse_button(sid_b, true, 500, 500, 0, 0, 1920, 1080);
  ASSERT_TRUE(bridge.observe(second));
  bridge.drain_outbound(messages);
  ASSERT_EQ(messages.size(), 2);
  EXPECT_EQ(messages[0].target, sid_a);
  EXPECT_EQ(read_u64(messages[0].bytes, 8), first_activation);
  EXPECT_EQ(read_u16(messages[0].bytes, 2) & 0x0003, 0);
  EXPECT_EQ(messages[1].target, sid_b);
  EXPECT_NE(read_u16(messages[1].bytes, 2) & 0x0003, 0);

  bridge.session_stopped(sid_a);
  bridge.session_stopped(sid_b);
}

TEST(TextContextBridge, DragAndCancelledTouchDoNotActivateTextInput) {
  constexpr text_context::session_id sid = 0x5445585444524147ULL;
  auto &bridge = text_context::bridge_t::instance();
  bridge.session_started(sid);

  bridge.record_touch(sid, 1, 10, 100, 100, 0, 0, 1920, 1080);
  bridge.record_touch(sid, 3, 10, 160, 100, 0, 0, 1920, 1080);
  bridge.record_touch(sid, 2, 10, 160, 100, 0, 0, 1920, 1080);

  text_context::observation_t observation;
  observation.source = text_context::source_e::uia;
  observation.active = true;
  observation.editable = true;
  observation.element_rect = text_context::screen_rect_t {50, 50, 250, 150};
  EXPECT_FALSE(bridge.observe(observation));

  bridge.record_touch(sid, 1, 11, 100, 100, 0, 0, 1920, 1080);
  bridge.record_touch(sid, 4, 11, 100, 100, 0, 0, 1920, 1080);
  EXPECT_FALSE(bridge.observe(observation));

  bridge.record_touch(sid, 1, 12, 100, 100, 0, 0, 1920, 1080);
  bridge.record_touch(sid, 7, 0, 0, 0, 0, 0, 1920, 1080);
  EXPECT_FALSE(bridge.observe(observation));
  bridge.session_stopped(sid);
}

TEST(TextContextBridge, RepeatedTouchDownKeepsTheOriginalCandidate) {
  constexpr text_context::session_id sid = 0x5445585444555044ULL;
  auto &bridge = text_context::bridge_t::instance();
  bridge.session_started(sid);
  bridge.record_touch(sid, 1, 7, 100, 100, 0, 0, 1920, 1080);
  bridge.record_touch(sid, 1, 7, 500, 500, 0, 0, 1920, 1080);
  // The repeated down is idempotent; the up still finalizes the original
  // candidate at its original position.
  bridge.record_touch(sid, 2, 7, 100, 100, 0, 0, 1920, 1080);

  text_context::observation_t observation;
  observation.source = text_context::source_e::uia;
  observation.active = true;
  observation.editable = true;
  observation.element_rect = text_context::screen_rect_t {50, 50, 150, 150};
  EXPECT_TRUE(bridge.observe(observation));

  bridge.session_stopped(sid);
}

TEST(TextContextBridge, ActiveTouchCountIsBoundedPerSession) {
  constexpr text_context::session_id sid = 0x544558544c494d54ULL;
  auto &bridge = text_context::bridge_t::instance();
  bridge.session_started(sid);
  for (std::uint32_t pointer_id = 0; pointer_id < 16; ++pointer_id) {
    bridge.record_touch(sid, 1, pointer_id, 100, 100, 0, 0, 1920, 1080);
  }
  bridge.record_touch(sid, 1, 99, 500, 500, 0, 0, 1920, 1080);

  text_context::observation_t observation;
  observation.source = text_context::source_e::uia;
  observation.active = true;
  observation.editable = true;
  observation.element_rect = text_context::screen_rect_t {450, 450, 550, 550};
  EXPECT_FALSE(bridge.observe(observation));

  bridge.record_touch(sid, 7, 0, 0, 0, 0, 0, 1920, 1080);
  bridge.session_stopped(sid);
}

TEST(TextContextBridge, MouseDragDoesNotActivateTextInput) {
  constexpr text_context::session_id sid = 0x544558544d445241ULL;
  auto &bridge = text_context::bridge_t::instance();
  bridge.session_started(sid);
  bridge.record_mouse_button(sid, false, 100, 100, 0, 0, 1920, 1080);
  bridge.record_mouse_button(sid, true, 180, 100, 0, 0, 1920, 1080);

  text_context::observation_t observation;
  observation.source = text_context::source_e::uia;
  observation.active = true;
  observation.editable = true;
  observation.element_rect = text_context::screen_rect_t {50, 50, 250, 150};
  EXPECT_FALSE(bridge.observe(observation));
  bridge.session_stopped(sid);
}

TEST(TextContextBridge, CachedUiaFocusMatchesClickIntoAlreadyFocusedEditor) {
  constexpr text_context::session_id sid = 0x5445585443414348ULL;
  auto &bridge = text_context::bridge_t::instance();
  bridge.session_started(sid);
  bridge.notify_gui_alive(false, true, true, true, 1, "test-agent");

  text_context::observation_t observation;
  observation.source = text_context::source_e::uia;
  observation.active = true;
  observation.editable = true;
  observation.element_rect = text_context::screen_rect_t {100, 100, 500, 300};
  EXPECT_FALSE(bridge.observe(observation));

  bridge.record_mouse_button(sid, false, 250, 180, 0, 0, 1920, 1080);
  bridge.record_mouse_button(sid, true, 250, 180, 0, 0, 1920, 1080);
  std::deque<text_context::outbound_msg_t> messages;
  bridge.drain_outbound(messages);
  ASSERT_EQ(messages.size(), 1);
  EXPECT_EQ(messages.front().target, sid);
  EXPECT_EQ(messages.front().bytes[25], static_cast<std::uint8_t>(text_context::cause_e::remote_mouse));

  bridge.session_stopped(sid);
}

TEST(TextContextBridge, NonEditableTransitionInvalidatesCachedUiaFocus) {
  constexpr text_context::session_id sid = 0x544558544e454741ULL;
  auto &bridge = text_context::bridge_t::instance();
  bridge.session_started(sid);
  bridge.notify_gui_alive(false, true, true, true, 1, "test-agent");

  text_context::observation_t editable;
  editable.source = text_context::source_e::uia;
  editable.active = true;
  editable.editable = true;
  editable.element_rect = text_context::screen_rect_t {100, 100, 500, 300};
  EXPECT_FALSE(bridge.observe(editable));

  auto non_editable = editable;
  non_editable.editable = false;
  EXPECT_FALSE(bridge.observe(non_editable));
  bridge.record_touch(sid, 1, 42, 250, 180, 0, 0, 1920, 1080);

  std::deque<text_context::outbound_msg_t> messages;
  bridge.drain_outbound(messages);
  EXPECT_TRUE(messages.empty());
  bridge.record_touch(sid, 2, 42, 250, 180, 0, 0, 1920, 1080);
  bridge.session_stopped(sid);
}

TEST(TextContextBridge, RemoteClickOnNonEditableElementDeactivatesTheActiveContext) {
  constexpr text_context::session_id sid = 0x5445585444454143ULL;
  auto &bridge = text_context::bridge_t::instance();
  bridge.session_started(sid);

  text_context::observation_t editable;
  editable.source = text_context::source_e::uia;
  editable.active = true;
  editable.editable = true;
  editable.element_rect = text_context::screen_rect_t {100, 100, 500, 300};
  bridge.record_touch(sid, 1, 1, 200, 180, 0, 0, 1920, 1080);
  bridge.record_touch(sid, 2, 1, 200, 180, 0, 0, 1920, 1080);
  ASSERT_TRUE(bridge.observe(editable));

  std::deque<text_context::outbound_msg_t> messages;
  bridge.drain_outbound(messages);
  ASSERT_EQ(messages.size(), 1);
  const auto activation_id = read_u64(messages.front().bytes, 8);
  messages.clear();

  bridge.record_touch(sid, 1, 2, 800, 500, 0, 0, 1920, 1080);
  bridge.record_touch(sid, 2, 2, 800, 500, 0, 0, 1920, 1080);
  auto non_editable = editable;
  non_editable.editable = false;
  non_editable.element_rect = text_context::screen_rect_t {700, 450, 900, 550};
  ASSERT_TRUE(bridge.observe(non_editable));
  bridge.drain_outbound(messages);
  ASSERT_EQ(messages.size(), 1);
  EXPECT_EQ(read_u64(messages.front().bytes, 8), activation_id);
  const auto flags = read_u16(messages.front().bytes, 2);
  EXPECT_NE(flags & 0x0080, 0);
  EXPECT_EQ(flags & 0x0002, 0);

  bridge.session_stopped(sid);
}

TEST(TextContextBridge, TransientDeactivationDoesNotConsumeTheNextEditorActivation) {
  constexpr text_context::session_id sid = 0x5445585452414e53ULL;
  auto &bridge = text_context::bridge_t::instance();
  bridge.session_started(sid);

  text_context::observation_t first;
  first.source = text_context::source_e::uia;
  first.active = true;
  first.editable = true;
  first.element_rect = text_context::screen_rect_t {100, 100, 300, 200};
  bridge.record_mouse_button(sid, false, 150, 150, 0, 0, 1920, 1080);
  bridge.record_mouse_button(sid, true, 150, 150, 0, 0, 1920, 1080);
  ASSERT_TRUE(bridge.observe(first));
  std::deque<text_context::outbound_msg_t> messages;
  bridge.drain_outbound(messages);
  messages.clear();

  bridge.record_mouse_button(sid, false, 450, 150, 0, 0, 1920, 1080);
  bridge.record_mouse_button(sid, true, 450, 150, 0, 0, 1920, 1080);
  auto transient = first;
  transient.active = false;
  transient.editable = false;
  transient.element_rect.reset();
  ASSERT_TRUE(bridge.observe(transient));

  auto second = first;
  second.element_rect = text_context::screen_rect_t {400, 100, 600, 200};
  ASSERT_TRUE(bridge.observe(second));
  bridge.drain_outbound(messages);
  ASSERT_EQ(messages.size(), 2);
  EXPECT_EQ(read_u16(messages[0].bytes, 2) & 0x0002, 0);
  EXPECT_NE(read_u16(messages[1].bytes, 2) & 0x0002, 0);

  bridge.session_stopped(sid);
}

TEST(TextContextBridge, ObservationBeforeGestureCompletionDoesNotActivate) {
  constexpr text_context::session_id sid = 0x5445585450524f44ULL;
  auto &bridge = text_context::bridge_t::instance();
  bridge.session_started(sid);
  bridge.notify_gui_alive(false, true, true, true, 1, "test-agent");

  text_context::observation_t observation;
  observation.source = text_context::source_e::uia;
  observation.active = true;
  observation.editable = true;
  observation.element_rect = text_context::screen_rect_t {100, 100, 500, 300};

  // The observation and the cached UIA snapshot both arrive while the finger
  // is still down; neither may consume a gesture that can still turn into a
  // drag or a cancel.
  bridge.record_touch(sid, 1, 5, 250, 180, 0, 0, 1920, 1080);
  EXPECT_FALSE(bridge.observe(observation));

  // The gesture completes as a clean tap: now it may be consumed.
  bridge.record_touch(sid, 2, 5, 250, 180, 0, 0, 1920, 1080);
  std::deque<text_context::outbound_msg_t> messages;
  bridge.drain_outbound(messages);
  ASSERT_EQ(messages.size(), 1);
  EXPECT_EQ(messages.front().target, sid);
  bridge.session_stopped(sid);
}

TEST(TextContextBridge, GestureFinalizedAsDragStaysIneligible) {
  constexpr text_context::session_id sid = 0x5445585447524147ULL;
  auto &bridge = text_context::bridge_t::instance();
  bridge.session_started(sid);
  bridge.notify_gui_alive(false, true, true, true, 1, "test-agent");

  text_context::observation_t observation;
  observation.source = text_context::source_e::uia;
  observation.active = true;
  observation.editable = true;
  observation.element_rect = text_context::screen_rect_t {50, 50, 550, 350};

  bridge.record_touch(sid, 1, 6, 250, 180, 0, 0, 1920, 1080);
  bridge.record_touch(sid, 3, 6, 450, 180, 0, 0, 1920, 1080);
  bridge.record_touch(sid, 2, 6, 450, 180, 0, 0, 1920, 1080);
  EXPECT_FALSE(bridge.observe(observation));

  std::deque<text_context::outbound_msg_t> messages;
  bridge.drain_outbound(messages);
  EXPECT_TRUE(messages.empty());
  bridge.session_stopped(sid);
}

TEST(TextContextBridge, DisablingUiAClearsTheCachedFocusedRectangle) {
  constexpr text_context::session_id sid = 0x5445585354414c45ULL;
  auto &bridge = text_context::bridge_t::instance();
  bridge.session_started(sid);
  bridge.notify_gui_alive(false, true, true, true, 1, "test-agent");

  text_context::observation_t observation;
  observation.source = text_context::source_e::uia;
  observation.active = true;
  observation.editable = true;
  observation.element_rect = text_context::screen_rect_t {100, 100, 500, 300};
  EXPECT_FALSE(bridge.observe(observation));

  bridge.record_mouse_button(sid, false, 250, 180, 0, 0, 1920, 1080);
  bridge.record_mouse_button(sid, true, 250, 180, 0, 0, 1920, 1080);
  std::deque<text_context::outbound_msg_t> messages;
  bridge.drain_outbound(messages);
  ASSERT_EQ(messages.size(), 1);
  messages.clear();

  // The GUI reports UIA unavailable (and later recovers): the rectangle
  // cached from the previous instance must not survive either transition.
  bridge.notify_gui_alive(false, false, false, false, 1, "test-agent");
  bridge.record_mouse_button(sid, false, 250, 180, 0, 0, 1920, 1080);
  bridge.record_mouse_button(sid, true, 250, 180, 0, 0, 1920, 1080);
  bridge.drain_outbound(messages);
  EXPECT_TRUE(messages.empty());

  bridge.notify_gui_alive(false, true, true, true, 1, "test-agent");
  bridge.record_mouse_button(sid, false, 250, 180, 0, 0, 1920, 1080);
  bridge.record_mouse_button(sid, true, 250, 180, 0, 0, 1920, 1080);
  bridge.drain_outbound(messages);
  EXPECT_TRUE(messages.empty());

  bridge.session_stopped(sid);
}

TEST(TextContextBridge, RightClickAndScrollCancelThePendingMouseCandidate) {
  constexpr text_context::session_id sid = 0x5445585249474854ULL;
  auto &bridge = text_context::bridge_t::instance();
  bridge.session_started(sid);
  bridge.notify_gui_alive(false, true, true, true, 1, "test-agent");

  text_context::observation_t observation;
  observation.source = text_context::source_e::uia;
  observation.active = true;
  observation.editable = true;
  observation.element_rect = text_context::screen_rect_t {100, 100, 500, 300};
  EXPECT_FALSE(bridge.observe(observation));

  bridge.record_mouse_button(sid, false, 250, 180, 0, 0, 1920, 1080);
  bridge.cancel_mouse(sid);
  bridge.record_mouse_button(sid, true, 250, 180, 0, 0, 1920, 1080);

  std::deque<text_context::outbound_msg_t> messages;
  bridge.drain_outbound(messages);
  EXPECT_TRUE(messages.empty());
  bridge.session_stopped(sid);
}

TEST(TextContextBridge, TouchPrefersOneDetailedActivationAcrossObservationOrders) {
  constexpr text_context::session_id sid = 0x544558544f524445ULL;
  text_context::timed_bridge_t test;
  auto &bridge = test.bridge;
  bridge.notify_gui_alive(true, true, true, true, 1, "test-agent");
  text_context::observation_t pane;
  pane.agent_id = "test-agent";
  pane.generation = 1;
  pane.active = pane.editable = pane.pane_visible = pane.auto_show = true;
  auto editor = pane;
  editor.source = text_context::source_e::uia;
  editor.pane_visible = editor.auto_show = false;
  editor.multiline = true;
  editor.element_rect = text_context::screen_rect_t {-900, 100, -600, 200};
  editor.caret_rect = text_context::screen_rect_t {-810, 110, -809, 130};

  for (const std::string order : {"uia only", "uia first", "pane first", "separate batches",
                                  "cache hit", "cache miss", "pane only"}) {
    SCOPED_TRACE(order);
    bridge.session_started(sid);
    if (order == "cache hit" || order == "cache miss") {
      auto cached = editor;
      if (order == "cache miss") {
        cached.element_rect = text_context::screen_rect_t {100, 100, 400, 200};
        cached.caret_rect.reset();
        cached.multiline = false;
      }
      EXPECT_FALSE(bridge.observe(cached));
    }
    bridge.record_touch(sid, 1, 1, -800, 120, -1000, 0, 1000, 800);
    bridge.record_touch(sid, 2, 1, -800, 120, -1000, 0, 1000, 800);
    std::deque<text_context::outbound_msg_t> messages;
    if (order == "uia first" || order == "uia only") {
      EXPECT_TRUE(bridge.observe(editor));
    }
    if (order != "uia only") bridge.observe(pane);
    if (order == "separate batches" || order == "pane only") {
      bridge.drain_outbound(messages);
      EXPECT_TRUE(messages.empty());
    }
    if (order == "pane only") {
      test.now += std::chrono::milliseconds(180);
    }
    else if (order == "pane first" || order == "separate batches" || order == "cache miss") {
      EXPECT_TRUE(bridge.observe(editor));
    }
    bridge.drain_outbound(messages);
    EXPECT_EQ(messages.size(), 1u);
    if (messages.size() == 1) {
      const auto &bytes = messages.front().bytes;
      EXPECT_EQ(messages.front().target, sid);
      EXPECT_EQ(read_u32(bytes, 4), 1u);
      EXPECT_EQ(read_u64(bytes, 8), 1u);
      EXPECT_EQ(read_u64(bytes, 16), 1u);
      EXPECT_EQ(read_u32(bytes, 28), 200u);
      EXPECT_EQ(read_u32(bytes, 32), 120u);
      EXPECT_EQ(bytes[26], 0);
      EXPECT_EQ(bytes[27], 0);
      const bool fallback = order == "pane only";
      EXPECT_EQ(bytes[24], fallback ? 1 : 2);
      EXPECT_EQ(read_u16(bytes, 2) & 0x0068, fallback ? 0 : 0x0068);
      EXPECT_EQ(read_u32(bytes, 36), fallback ? 0u : 100u);
      EXPECT_EQ(read_u32(bytes, 52), fallback ? 0u : 190u);
    }
    editor.multiline = false;
    EXPECT_FALSE(bridge.observe(editor));
    editor.multiline = true;
    messages.clear();
    bridge.drain_outbound(messages);
    EXPECT_TRUE(messages.empty());
    bridge.session_stopped(sid);
  }
  bridge.notify_gui_alive(false, false, false, false, 1, "test-agent");
}

TEST(TextContextBridge, PendingPaneCannotSurviveFocusOrOwnerChanges) {
  constexpr text_context::session_id sid = 0x5445585450454e44ULL;
  for (const std::string change : {"stop", "switch", "disable", "disconnect",
                                   "deactivate", "miss", "new tap", "scroll", "generation"}) {
    SCOPED_TRACE(change);
    text_context::timed_bridge_t test;
    auto &bridge = test.bridge;
    bridge.notify_gui_alive(true, true, true, true, 1, "test-agent");
    bridge.session_started(sid);
    bridge.record_touch(sid, 1, 1, 200, 120, 0, 0, 800, 600);
    bridge.record_touch(sid, 2, 1, 200, 120, 0, 0, 800, 600);
    text_context::observation_t pane;
    pane.agent_id = "test-agent";
    pane.generation = 1;
    pane.active = pane.editable = pane.pane_visible = pane.auto_show = true;
    EXPECT_TRUE(bridge.observe(pane));
    EXPECT_FALSE(bridge.observe(pane));
    if (change == "stop") {
      bridge.session_stopped(sid);
      bridge.session_started(sid);
    }
    else if (change == "switch") {
      bridge.session_started(sid + 1);
    }
    else if (change == "disable" || change == "disconnect") {
      bridge.notify_gui_alive(false, false, change == "disable", false, 1, "test-agent");
      EXPECT_FALSE(bridge.observe(pane));
      bridge.notify_gui_alive(true, true, true, true, 1, "test-agent");
      EXPECT_FALSE(bridge.observe(pane));
    }
    else if (change == "generation") {
      bridge.notify_gui_alive(true, true, true, true, 2, "test-agent");
      EXPECT_FALSE(bridge.observe(pane));
      pane.generation = 2;
      EXPECT_FALSE(bridge.observe(pane));
    }
    else if (change == "new tap") {
      bridge.record_touch(sid, 1, 2, 400, 150, 0, 0, 800, 600);
      bridge.record_touch(sid, 2, 2, 400, 150, 0, 0, 800, 600);
    }
    else if (change == "scroll") {
      bridge.cancel_mouse(sid);
    }
    else {
      text_context::observation_t focus;
      focus.agent_id = pane.agent_id;
      focus.generation = pane.generation;
      focus.source = text_context::source_e::uia;
      focus.active = focus.editable = change == "miss";
      focus.element_rect = text_context::screen_rect_t {400, 200, 600, 250};
      EXPECT_FALSE(bridge.observe(focus));
    }
    test.now += std::chrono::milliseconds(125);
    std::deque<text_context::outbound_msg_t> messages;
    bridge.drain_outbound(messages);
    EXPECT_TRUE(messages.empty());
    bridge.session_stopped(sid);
    bridge.session_stopped(sid + 1);
    bridge.notify_gui_alive(false, false, false, false, change == "generation" ? 2 : 1, "test-agent");
  }
}

TEST(TextContextBridge, LateUiaCannotReuseEarlierTapAfterPaneFallback) {
  constexpr text_context::session_id sid = 0x544558544c415445ULL;
  text_context::timed_bridge_t test;
  auto &bridge = test.bridge;
  bridge.notify_gui_alive(true, true, true, true, 1, "test-agent");
  bridge.session_started(sid);
  for (int i = 1; i <= 2; ++i) {
    bridge.record_touch(sid, 1, i, 100, 120, 0, 0, 800, 600);
    bridge.record_touch(sid, 2, i, 100, 120, 0, 0, 800, 600);
  }
  text_context::observation_t pane;
  pane.agent_id = "test-agent";
  pane.generation = 1;
  pane.active = pane.editable = pane.pane_visible = pane.auto_show = true;
  EXPECT_TRUE(bridge.observe(pane));
  test.now += std::chrono::milliseconds(150);
  std::deque<text_context::outbound_msg_t> messages;
  bridge.drain_outbound(messages);
  EXPECT_EQ(messages.size(), 1u);
  if (!messages.empty()) {
    EXPECT_EQ(read_u64(messages.front().bytes, 16), 2u);
  }

  text_context::observation_t editor;
  editor.agent_id = pane.agent_id;
  editor.generation = pane.generation;
  editor.source = text_context::source_e::uia;
  editor.active = editor.editable = true;
  editor.element_rect = text_context::screen_rect_t {50, 100, 200, 140};
  EXPECT_FALSE(bridge.observe(editor));
  bridge.drain_outbound(messages);
  EXPECT_EQ(messages.size(), 1u);
  bridge.session_stopped(sid);
  bridge.notify_gui_alive(false, false, false, false, 1, "test-agent");
}

TEST(TextContextBridge, CompactSearchNeedsAHitOnTheExpandedField) {
  constexpr text_context::session_id sid = 0x534541524348ULL;
  auto &bridge = text_context::bridge_t::instance();
  bridge.notify_gui_alive(true, true, true, true, 1, "test-agent");
  text_context::observation_t field;
  field.agent_id = "test-agent";
  field.generation = 1;
  field.source = text_context::source_e::uia;
  field.active = field.editable = true;
  field.element_rect = text_context::screen_rect_t {64, 24, 436, 48};
  for (const auto cause : {text_context::cause_e::remote_touch, text_context::cause_e::remote_mouse}) {
    bridge.session_started(sid);
    auto click = [&](int x, int y) {
      if (cause == text_context::cause_e::remote_touch) {
        bridge.record_touch(sid, 1, 1, x, y, 0, 0, 460, 540);
        bridge.record_touch(sid, 2, 1, x, y, 0, 0, 460, 540);
      }
      else {
        bridge.record_mouse_button(sid, false, x, y, 0, 0, 460, 540);
        bridge.record_mouse_button(sid, true, x, y, 0, 0, 460, 540);
      }
    };
    click(28, 28);  // The icon is outside the newly focused field.
    EXPECT_FALSE(bridge.observe(field));
    std::deque<text_context::outbound_msg_t> messages;
    bridge.drain_outbound(messages);
    EXPECT_TRUE(messages.empty());
    click(120, 36);  // No second focus event: hit the cached field.
    bridge.drain_outbound(messages);
    EXPECT_EQ(messages.size(), 1u);
    if (!messages.empty()) {
      EXPECT_EQ(messages.front().target, sid);
      EXPECT_EQ(read_u64(messages.front().bytes, 8), 1u);
      EXPECT_EQ(read_u64(messages.front().bytes, 16), 2u);
      EXPECT_EQ(messages.front().bytes[25], static_cast<std::uint8_t>(cause));
      EXPECT_EQ(read_u32(messages.front().bytes, 28), 120u);
    }
    bridge.session_stopped(sid);
  }
  bridge.notify_gui_alive(false, false, false, false, 1, "test-agent");
}

TEST(TextContextBridge, PaneMatchedBeforeDeadlineSurvivesDeferredDrain) {
  constexpr text_context::session_id sid = 0x50414e454c415445ULL;
  text_context::timed_bridge_t test;
  auto &bridge = test.bridge;
  bridge.notify_gui_alive(true, true, true, true, 1, "test-agent");
  bridge.session_started(sid);
  bridge.record_touch(sid, 1, 1, 100, 120, 0, 0, 800, 600);
  bridge.record_touch(sid, 2, 1, 100, 120, 0, 0, 800, 600);
  text_context::observation_t pane;
  pane.agent_id = "test-agent";
  pane.generation = 1;
  pane.active = pane.editable = pane.pane_visible = pane.auto_show = true;
  test.now += std::chrono::milliseconds(1000);
  EXPECT_TRUE(bridge.observe(pane));
  test.now += std::chrono::milliseconds(260);
  std::deque<text_context::outbound_msg_t> messages;
  bridge.drain_outbound(messages);
  EXPECT_FALSE(bridge.observe(pane));
  bridge.drain_outbound(messages);
  EXPECT_EQ(messages.size(), 1u);
  if (!messages.empty()) {
    EXPECT_EQ(messages.front().target, sid);
    EXPECT_EQ(read_u64(messages.front().bytes, 16), 1u);
    EXPECT_EQ(messages.front().bytes[24], static_cast<std::uint8_t>(text_context::source_e::input_pane));
  }
  bridge.session_stopped(sid);
  bridge.notify_gui_alive(false, false, false, false, 1, "test-agent");
}

TEST(TextContextBridge, UiaHitInheritsOnlyTheReservedTapAcrossTheMatchDeadline) {
  using namespace std::chrono_literals;
  constexpr text_context::session_id sid = 0x5549414c415445ULL;
  constexpr text_context::session_id mouse_sid = sid + 1;
  text_context::timed_bridge_t test;
  auto &bridge = test.bridge;
  bridge.notify_gui_alive(true, true, true, true, 1, "test-agent");
  bridge.session_started(sid);
  bridge.session_started(mouse_sid);
  // The other session's mouse click has the same coordinates and token.
  // Backdating every candidate would make the UIA hit ambiguous.
  bridge.record_mouse_button(mouse_sid, false, 100, 120, 0, 0, 800, 600);
  bridge.record_mouse_button(mouse_sid, true, 100, 120, 0, 0, 800, 600);
  bridge.record_touch(sid, 1, 1, 100, 120, 0, 0, 800, 600);
  bridge.record_touch(sid, 2, 1, 100, 120, 0, 0, 800, 600);
  const auto up = test.now;
  text_context::observation_t pane;
  pane.agent_id = "test-agent";
  pane.generation = 1;
  pane.active = pane.editable = pane.pane_visible = pane.auto_show = true;
  auto editor = pane;
  editor.source = text_context::source_e::uia;
  editor.pane_visible = editor.auto_show = false;
  editor.multiline = true;
  editor.element_rect = text_context::screen_rect_t {50, 100, 200, 140};
  editor.caret_rect = text_context::screen_rect_t {91, 105, 92, 130};

  // The edge arrives inside the 1200 ms window. The detail arrives
  // outside it, but before the reserved fallback has been drained.
  test.now = up + 1150ms;
  EXPECT_TRUE(bridge.observe(pane));
  test.now = up + 1220ms;
  EXPECT_TRUE(bridge.observe(editor));
  std::deque<text_context::outbound_msg_t> messages;
  bridge.drain_outbound(messages);
  EXPECT_EQ(messages.size(), 1u);
  if (!messages.empty()) {
    const auto &bytes = messages.front().bytes;
    EXPECT_EQ(messages.front().target, sid);
    EXPECT_EQ(bytes[24], static_cast<std::uint8_t>(text_context::source_e::uia));
    EXPECT_EQ(read_u64(bytes, 8), 1u);
    EXPECT_EQ(read_u64(bytes, 16), 1u);
    EXPECT_EQ(read_u16(bytes, 2) & 0x0068, 0x0068);
    EXPECT_EQ(read_u32(bytes, 36), 50u);
    EXPECT_EQ(read_u32(bytes, 52), 91u);
  }
  messages.clear();
  test.now = up + 1300ms;
  bridge.drain_outbound(messages);
  EXPECT_TRUE(messages.empty());
  bridge.session_stopped(mouse_sid);
  bridge.session_stopped(sid);
  // An edge that first arrives after the deadline cannot reserve a tap.
  bridge.session_started(sid);
  bridge.record_touch(sid, 1, 2, 100, 120, 0, 0, 800, 600);
  bridge.record_touch(sid, 2, 2, 100, 120, 0, 0, 800, 600);
  test.now += 1201ms;
  EXPECT_FALSE(bridge.observe(pane));
  EXPECT_FALSE(bridge.observe(editor));
  test.now += 150ms;
  bridge.drain_outbound(messages);
  EXPECT_TRUE(messages.empty());
  bridge.session_stopped(sid);
  bridge.notify_gui_alive(false, false, false, false, 1, "test-agent");
}

TEST(TextContextBridge, ObserverResetKeepsOnlyDeactivationOfDispatchedFocus) {
  constexpr text_context::session_id sid = 0x5245534554554941ULL;
  auto &bridge = text_context::bridge_t::instance();
  auto click = [&](int x) {
    bridge.record_mouse_button(sid, false, x, 120, 0, 0, 800, 600);
    bridge.record_mouse_button(sid, true, x, 120, 0, 0, 800, 600);
  };
  for (const std::string scenario : {"close later", "close queued", "replacement queued", "replacement closed", "transfer queued", "never drained"}) {
    SCOPED_TRACE(scenario);
    bridge.notify_gui_alive(true, true, true, true, 1, "test-agent");
    bridge.session_started(sid);
    text_context::observation_t editor;
    editor.agent_id = "test-agent";
    editor.generation = 1;
    editor.source = text_context::source_e::uia;
    editor.active = editor.editable = true;
    editor.element_rect = text_context::screen_rect_t {50, 100, 200, 140};
    click(100);
    EXPECT_TRUE(bridge.observe(editor));
    std::deque<text_context::outbound_msg_t> messages;
    if (scenario != "never drained") {
      bridge.drain_outbound(messages);
      EXPECT_EQ(messages.size(), 1u);
      messages.clear();
    }
    auto close = editor;
    close.editable = false;
    close.element_rect = text_context::screen_rect_t {300, 100, 400, 140};
    const bool replacement = scenario == "replacement queued" || scenario == "replacement closed";
    if (replacement) click(120);
    const bool close_queued = scenario == "close queued" || scenario == "replacement closed";
    if (close_queued) {
      click(350);
      EXPECT_TRUE(bridge.observe(close));
    }
    if (scenario == "transfer queued") {
      // Both sessions start at activation 1. Only the old session's
      // deactivation should survive the reset, not the cached activation.
      bridge.session_started(sid + 1);
      bridge.record_mouse_button(sid + 1, false, 100, 120, 0, 0, 800, 600);
      bridge.record_mouse_button(sid + 1, true, 100, 120, 0, 0, 800, 600);
    }
    bridge.notify_gui_alive(true, true, true, true, 2, "test-agent");
    if (!close_queued && scenario != "transfer queued") {
      click(350);
      close.generation = 2;
      EXPECT_EQ(bridge.observe(close), scenario != "never drained");
    }
    bridge.drain_outbound(messages);
    EXPECT_EQ(messages.size(), scenario == "never drained" ? 0u : 1u);
    if (!messages.empty()) {
      EXPECT_EQ(messages.front().target, sid);
      EXPECT_EQ(read_u16(messages.front().bytes, 2) & 0x0002, 0);
      EXPECT_EQ(read_u64(messages.front().bytes, 8), 1u);
      if (scenario == "replacement closed") {
        EXPECT_GT(read_u32(messages.front().bytes, 4), 2u);
        EXPECT_EQ(read_u64(messages.front().bytes, 16), 1u);
      }
      else {
        EXPECT_EQ(read_u32(messages.front().bytes, 4), replacement ? 3u : 2u);
      }
    }
    if (scenario == "transfer queued") bridge.session_stopped(sid + 1);
    bridge.session_stopped(sid);
    bridge.notify_gui_alive(false, false, false, false, 2, "test-agent");
    bridge.notify_gui_alive(false, false, false, false, 1, "stopped-agent");
  }
}
