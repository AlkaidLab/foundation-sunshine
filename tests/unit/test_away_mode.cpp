/**
 * @file tests/unit/test_away_mode.cpp
 * @brief Tests for the away-mode display power command selection.
 */
#include "../tests_common.h"

#include <src/platform/linux/away_mode.h>

namespace {
  using namespace platf::away_mode;
}

TEST(AwayModePowerCommand, WaylandSessionsSwitchTheDisplayWithKscreenDoctor) {
  const auto off = display_power_command(false, true);
  ASSERT_TRUE(off.has_value());
  EXPECT_EQ(*off, "kscreen-doctor --dpms off");

  const auto on = display_power_command(true, true);
  ASSERT_TRUE(on.has_value());
  EXPECT_EQ(*on, "kscreen-doctor --dpms on");
}

TEST(AwayModePowerCommand, X11SessionsHaveNoHelperAndSaySo) {
  EXPECT_FALSE(display_power_command(false, false).has_value());
  EXPECT_FALSE(display_power_command(true, false).has_value());
}
