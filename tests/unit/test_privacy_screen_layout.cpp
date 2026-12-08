#include <gtest/gtest.h>

#include "src/platform/windows/privacy_screen_layout.h"
#ifdef _WIN32
  #include "src/platform/windows/privacy_screen_input.h"
#endif

namespace platf::privacy_screen::detail {
  namespace {
#ifdef _WIN32
    TEST(PrivacyInput, ReleasesExistingPressesOnceAndPreservesInjectedInput) {
      held_inputs_t held;
      held.snapshot([](unsigned vk) { return vk == VK_LSHIFT || vk == VK_LBUTTON || vk == VK_XBUTTON2; });
      EXPECT_FALSE(held.allow(VK_LSHIFT, false, false));
      EXPECT_TRUE(held.allow(VK_LSHIFT, true, false));
      EXPECT_FALSE(held.allow(VK_LSHIFT, true, false));
      EXPECT_TRUE(held.allow_mouse(WM_LBUTTONUP, 0, false));
      EXPECT_FALSE(held.allow_mouse(WM_LBUTTONUP, 0, false));
      EXPECT_FALSE(held.allow_mouse(WM_XBUTTONUP, MAKELONG(0, XBUTTON1), false));
      EXPECT_TRUE(held.allow_mouse(WM_XBUTTONUP, MAKELONG(0, XBUTTON2), true));
      EXPECT_FALSE(held.allow_mouse(WM_XBUTTONUP, MAKELONG(0, XBUTTON2), false));
      EXPECT_FALSE(held.allow_mouse(WM_MOUSEMOVE, 0, false));
      EXPECT_TRUE(held.allow_mouse(WM_MOUSEMOVE, 0, true));
      EXPECT_TRUE(held.allow(VK_SPACE, false, true));
    }

#endif

    constexpr bounds_t vdd { 0, 0, 2560, 1440 };
    constexpr bounds_t left { -1920, 0, 0, 1080 };
    constexpr bounds_t above { 0, -1920, 1080, 0 };

    TEST(PrivacyScreenLayout, RequiresCaptureTargetEvenWhenHeadless) {
      EXPECT_FALSE(has_separate_outputs({}, { left }));
      EXPECT_FALSE(has_separate_outputs({}, {}));
      EXPECT_TRUE(has_separate_outputs(vdd, {}));
    }

    TEST(PrivacyScreenLayout, CoversExtendedMonitorsWithNegativeCoordinates) {
      EXPECT_TRUE(has_separate_outputs(vdd, { above, left, { 2560, 0, 4480, 1080 } }));
    }

    TEST(PrivacyScreenLayout, RejectsMirroringAndSinglePixelOverlap) {
      EXPECT_FALSE(has_separate_outputs(vdd, { left, vdd }));
      EXPECT_FALSE(has_separate_outputs(vdd, { above, { -1919, 0, 1, 1080 } }));
    }

    TEST(PrivacyScreenLayout, FitsWideArtOnPortraitAndUltrawideScreens) {
      EXPECT_EQ(fit_picture(1920, 1080, 1080, 1920), (bounds_t { 0, 656, 1080, 1263 }));
      EXPECT_EQ(fit_picture(1920, 1080, 3440, 1440), (bounds_t { 440, 0, 3000, 1440 }));
      EXPECT_EQ(fit_picture(1920, 1080, 3840, 2160), (bounds_t { 0, 0, 3840, 2160 }));
    }

    TEST(PrivacyScreenLayout, OnlyTakesAnUnrestrictedCursorAndYieldsToGames) {
      constexpr bounds_t desktop { -1920, 0, 2560, 1440 };
      constexpr bounds_t game { 300, 100, 1500, 900 };
      EXPECT_EQ(cursor_clip_action(desktop, desktop, vdd, false), cursor_clip_e::confine_to_vdd);
      EXPECT_EQ(cursor_clip_action(vdd, desktop, vdd, true), cursor_clip_e::session_limit);
      EXPECT_EQ(cursor_clip_action(vdd, desktop, vdd, false), cursor_clip_e::game_limit);
      EXPECT_EQ(cursor_clip_action(game, desktop, vdd, true), cursor_clip_e::game_limit);
      EXPECT_EQ(cursor_clip_action(vdd, vdd, vdd, false), cursor_clip_e::game_limit);
    }
  }  // namespace
}  // namespace platf::privacy_screen::detail
