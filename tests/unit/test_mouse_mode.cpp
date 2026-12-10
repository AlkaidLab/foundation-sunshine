#include "src/mouse_mode_channel.h"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

#ifdef _WIN32
  #include "src/platform/mouse_mode.h"

  #include <thread>
#endif

namespace {
  using namespace std::chrono_literals;
  using namespace mouse_mode;
  namespace channel = mouse_mode_channel;
  namespace wire = streaming::mouse_mode_protocol;

  TEST(MouseModeProtocol, RequiresAvailableHostAndExplicitV1EncryptedClient) {
    EXPECT_EQ(wire::control_type, 0x550F);
    EXPECT_EQ(wire::feature_flag, 0x10000u);
    EXPECT_TRUE(wire::should_advertise(true, true));
    EXPECT_FALSE(wire::should_advertise(false, true));
    EXPECT_FALSE(wire::should_advertise(true, false));
    EXPECT_TRUE(wire::client_opted_in(13, wire::feature_flag | 0x40u, "1"));
    EXPECT_FALSE(wire::client_opted_in(1, wire::feature_flag, "1"));
    EXPECT_FALSE(wire::client_opted_in(13, 0x40u, "1"));
    EXPECT_FALSE(wire::client_opted_in(13, wire::feature_flag, ""));
    EXPECT_FALSE(wire::client_opted_in(13, wire::feature_flag, "2"));
  }

  TEST(MouseModeProtocol, EncodesFourBytesAndRejectsInvalidFields) {
    constexpr std::array<std::uint8_t, 4> desktop { 1, 0, 0, 0 }, captured { 1, 1, 3, 0 };
    EXPECT_EQ(wire::encode_hint(mode_e::absolute, reason_e::desktop), desktop);
    EXPECT_EQ(wire::encode_hint(mode_e::relative, reason_e::cursor_clipped), captured);
    std::string payload(reinterpret_cast<const char *>(captured.data()), captured.size());
    wire::hint_t hint;
    ASSERT_TRUE(wire::decode_hint(payload, hint));
    EXPECT_EQ(hint, (wire::hint_t { mode_e::relative, reason_e::cursor_clipped }));
    EXPECT_FALSE(wire::decode_hint(payload.substr(0, 3), hint));
    EXPECT_FALSE(wire::decode_hint(payload + 'x', hint));
    for (std::size_t i = 0; i < captured.size(); ++i) {
      auto invalid = payload;
      invalid[i] = static_cast<char>(0xff);
      EXPECT_FALSE(wire::decode_hint(invalid, hint)) << i;
    }
  }

  TEST(MouseModeGeometry, SameSizeClipOnAnotherMonitorIsNotCapture) {
    const rect_t monitor { 0, 0, 1920, 1080 }, local { 0, 0, 1280, 720 }, elsewhere { -1280, 0, 0, 720 };
    EXPECT_TRUE(is_clip_significantly_smaller(local, monitor));
    EXPECT_TRUE(is_window_clip(local, local, {}, monitor));
    EXPECT_FALSE(is_clip_significantly_smaller(elsewhere, monitor));
    EXPECT_FALSE(is_window_clip(elsewhere, elsewhere, {}, monitor));
    EXPECT_FALSE(is_clip_significantly_smaller({ -1, 0, 1279, 720 }, monitor));
    EXPECT_FALSE(is_clip_significantly_smaller(elsewhere, elsewhere));
    EXPECT_FALSE(is_window_clip(elsewhere, elsewhere, elsewhere, elsewhere));
  }

  TEST(MouseModeGeometry, NearFullscreenCaptureMustMatchClientOrWindowWithinTwoPixels) {
    const rect_t monitor { 0, 0, 1920, 1080 }, client { 30, 24, 1892, 1072 }, window { 22, 4, 1900, 1080 };
    EXPECT_FALSE(is_clip_significantly_smaller(client, monitor));
    EXPECT_TRUE(is_window_clip(client, client, window, monitor));
    EXPECT_TRUE(is_window_clip(window, client, window, monitor));
    EXPECT_TRUE(is_window_clip({ 32, 24, 1892, 1072 }, client, window, monitor));
    EXPECT_FALSE(is_window_clip({ 33, 24, 1892, 1072 }, client, window, monitor));
    EXPECT_FALSE(is_window_clip(monitor, client, window, monitor));
    EXPECT_FALSE(is_window_clip(window, monitor, window, monitor));
    EXPECT_FALSE(is_clip_significantly_smaller({ 0, 0, 1920, 1040 }, monitor));
  }

  TEST(MouseModeDecision, HiddenCursorAloneIsNotCapture) {
    signals_t s;
    s.cursor_state_known = true;
    s.cursor_hidden = true;
    EXPECT_EQ(decide(s).mode, mode_e::absolute);
    s.clip_matches_window = true;
    EXPECT_EQ(decide(s), (decision_t { mode_e::relative, reason_e::cursor_clipped, detail_reason_e::window_clip }));
    s.clip_matches_window = false;
    s.window_mouse_capture = true;
    EXPECT_EQ(decide(s), (decision_t { mode_e::relative, reason_e::cursor_clipped, detail_reason_e::window_mouse_capture }));
    s.cursor_hidden = false;
    s.clip_matches_window = true;
    EXPECT_EQ(decide(s).mode, mode_e::absolute);
    s.cursor_clipped = true;
    EXPECT_EQ(decide(s).mode, mode_e::relative);
  }

  TEST(MouseModeDecision, FullscreenFallbackAndInactiveDesktopHaveDistinctPriority) {
    signals_t s;
    s.fullscreen_app = true;
    EXPECT_EQ(decide(s).reason, reason_e::fullscreen);
    s.cursor_state_known = true;
    EXPECT_EQ(decide(s).mode, mode_e::absolute);
    s.cursor_hidden = true;
    s.cursor_clipped = true;
    EXPECT_EQ(decide(s).reason, reason_e::cursor_hidden);
    s.desktop_active = false;
    EXPECT_EQ(decide(s).mode, mode_e::absolute);
    s.desktop_active = true;
    s.fullscreen_app = false;
    s.cursor_state_known = false;
    EXPECT_EQ(decide(s).mode, mode_e::absolute);
  }

  TEST(MouseModeDecision, DebounceDiscardsGlitchesAndHonorsBothConfirmationTimes) {
    debouncer_t d;
    const debouncer_t::clock_t::time_point t {};
    EXPECT_TRUE(d.update(t, mode_e::absolute, false, true));
    EXPECT_FALSE(d.update(t + 10ms, mode_e::relative, false, false));
    EXPECT_FALSE(d.update(t + 30ms, mode_e::absolute, false, false));
    EXPECT_FALSE(d.has_pending_transition());
    EXPECT_FALSE(d.update(t + 40ms, mode_e::relative, false, false));
    EXPECT_FALSE(d.update(t + 99ms, mode_e::relative, false, false));
    EXPECT_TRUE(d.update(t + 100ms, mode_e::relative, false, false));
    EXPECT_FALSE(d.update(t + 120ms, mode_e::absolute, true, false));
    EXPECT_FALSE(d.update(t + 159ms, mode_e::absolute, false, false));
    EXPECT_TRUE(d.update(t + 160ms, mode_e::absolute, false, false));
  }

  struct receiver_t {
    channel::delivery_t delivery;
    std::vector<wire::hint_t> received;

    void
    drain(bool writable = true) {
      delivery.send_pending([&](const channel::snapshot_t &s) {
        if (writable) {
          received.push_back({ s.mode, s.reason });
        }
        return writable;
      });
    }
  };

  class MouseModeChannel: public ::testing::Test {
  protected:
    void
    TearDown() override {
      channel::remove_session(1);
      channel::remove_session(2);
#ifdef _WIN32
      platf::set_mouse_mode_sampling_active(false);
#endif
    }
  };

  TEST_F(MouseModeChannel, LatePeerGetsLatestReasonWithoutRepushingToExistingPeer) {
    channel::set_session_enabled(1, true);
    receiver_t first, second;
    first.drain();
    EXPECT_TRUE(first.received.empty());
    channel::publish(mode_e::relative, reason_e::cursor_hidden, detail_reason_e::fullscreen_cursor_hidden);
    first.drain(false);
    first.drain();
    ASSERT_EQ(first.received.size(), 1u);
    EXPECT_EQ(first.received.back().reason, reason_e::cursor_hidden);
    channel::publish(mode_e::relative, reason_e::cursor_clipped, detail_reason_e::window_clip);
    channel::set_session_enabled(2, true);
    second.drain();
    first.drain();
    ASSERT_EQ(second.received.size(), 1u);
    EXPECT_EQ(second.received.back().reason, reason_e::cursor_clipped);
    EXPECT_EQ(first.received.size(), 1u);
    channel::publish(mode_e::absolute, reason_e::desktop, detail_reason_e::desktop);
    first.drain();
    second.drain();
    ASSERT_EQ(first.received.size(), 2u);
    ASSERT_EQ(second.received.size(), 2u);
    EXPECT_EQ(first.received.back().mode, mode_e::absolute);
    EXPECT_EQ(second.received.back(), first.received.back());

    channel::publish(mode_e::relative, reason_e::cursor_clipped, detail_reason_e::window_clip);
    first.drain(false);
    second.drain();
    channel::publish(mode_e::absolute, reason_e::desktop, detail_reason_e::desktop);
    first.drain();
    second.drain();
    EXPECT_EQ(first.received.size(), 2u);
    EXPECT_EQ(second.received.size(), 4u);
  }

  TEST_F(MouseModeChannel, LastDisconnectClearsCacheAndReconnectGetsFreshFirstHint) {
    channel::set_session_enabled(1, true);
    channel::set_session_enabled(2, true);
    channel::publish(mode_e::relative, reason_e::cursor_clipped, detail_reason_e::window_mouse_capture);
    channel::remove_session(1);
    EXPECT_TRUE(channel::active());
    receiver_t remaining;
    remaining.drain();
    ASSERT_EQ(remaining.received.size(), 1u);
    channel::remove_session(2);
    EXPECT_FALSE(channel::active());
    channel::publish(mode_e::relative, reason_e::cursor_hidden, detail_reason_e::fullscreen_cursor_hidden);
    channel::set_session_enabled(1, true);
    receiver_t reconnected;
    reconnected.drain();
    EXPECT_TRUE(reconnected.received.empty());
    channel::publish(mode_e::absolute, reason_e::desktop, detail_reason_e::desktop);
    reconnected.drain();
    reconnected.drain();
    ASSERT_EQ(reconnected.received.size(), 1u);
    EXPECT_EQ(reconnected.received.back().mode, mode_e::absolute);
  }

#ifdef _WIN32
  TEST_F(MouseModeChannel, WindowsSamplerPublishesFirstSnapshotAfterEachStart) {
    ASSERT_TRUE(platf::mouse_mode_hint_available());
    for (int i = 0; i < 2; ++i) {
      channel::set_session_enabled(1, true);
      ASSERT_TRUE(platf::set_mouse_mode_sampling_active(true));
      channel::snapshot_t hint;
      const auto deadline = std::chrono::steady_clock::now() + 5s;
      while (!channel::copy_latest(0, hint) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(5ms);
      }
      EXPECT_TRUE(hint.valid);
      channel::remove_session(1);
      ASSERT_TRUE(platf::set_mouse_mode_sampling_active(false));
      EXPECT_FALSE(channel::copy_latest(0, hint));
    }
  }
#endif
}  // namespace
