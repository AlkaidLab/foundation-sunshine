/**
 * @file tests/unit/test_mouse.cpp
 * @brief Regression tests for mouse buttons held when a stream ends.
 */
#include <gtest/gtest.h>
#include <moonlight-common-c/src/Limelight.h>

#include <src/config.h>
#include <src/input.h>

#include <utility>
#include <vector>

namespace {
  class MouseButtonTest: public ::testing::Test {
  protected:
    using events_t = std::vector<std::pair<int, bool>>;
    events_t events;
    bool original_mouse {};

    void
    SetUp() override {
      original_mouse = config::input.mouse;
      config::input.mouse = true;
      input::testing::set_mouse_button_sink([this](int button, bool release) {
        events.emplace_back(button, release);
      });
    }

    void
    TearDown() override {
      input::testing::release_held_mouse_buttons();
      input::testing::set_mouse_button_sink({});
      config::input.mouse = original_mouse;
    }
  };
}  // namespace

TEST_F(MouseButtonTest, DisconnectReleasesHeldX2ExactlyOnce) {
  auto stream = input::testing::make_input();
  input::testing::send_mouse_button_packet(stream, BUTTON_X2, false);
  input::testing::release_held_mouse_buttons();
  input::testing::release_held_mouse_buttons();
  EXPECT_EQ(events, (events_t { { BUTTON_X2, false }, { BUTTON_X2, true } }));
}

TEST_F(MouseButtonTest, ReleasedX2DoesNotAffectHeldX1) {
  auto stream = input::testing::make_input();
  input::testing::send_mouse_button_packet(stream, BUTTON_X1, false);
  input::testing::send_mouse_button_packet(stream, BUTTON_X2, false);
  input::testing::send_mouse_button_packet(stream, BUTTON_X2, true);
  EXPECT_EQ(events, (events_t { { BUTTON_X1, false }, { BUTTON_X2, false }, { BUTTON_X2, true } }));
  events.clear();
  input::testing::release_held_mouse_buttons();
  EXPECT_EQ(events, (events_t { { BUTTON_X1, true } }));
}
