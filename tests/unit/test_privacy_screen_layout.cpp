#include <gtest/gtest.h>

#include "src/display_device/artwork_display.h"
#include "src/platform/windows/privacy_screen_layout.h"
#ifdef _WIN32
  #include "src/platform/windows/privacy_screen_input.h"
#endif

namespace platf::privacy_screen::detail {
  namespace {
#ifdef _WIN32
    TEST(PrivacyInput, RejectsAnyUnprotectedLocalDigitizer) {
      using enum pointer_action_e;
      for (bool touch : { false, true }) {
        for (bool pen : { false, true }) {
          const pointer_redirections_t routes { touch, pen };
          EXPECT_EQ(routes.classify(POINTER_DEVICE_TYPE_TOUCH, L"Touchscreen"), touch ? covered : reject);
          EXPECT_EQ(routes.classify(POINTER_DEVICE_TYPE_INTEGRATED_PEN, L""), pen ? covered : reject);
          EXPECT_EQ(routes.classify(POINTER_DEVICE_TYPE_EXTERNAL_PEN, L""), pen ? covered : reject);
          EXPECT_EQ(routes.classify(POINTER_DEVICE_TYPE_TOUCH_PAD, L""), covered);
          EXPECT_EQ(routes.classify(POINTER_DEVICE_TYPE_MAX, L""), reject);
        }
      }
    }

    TEST(PrivacyInput, WarnsOnlyForUnredirectedWindowsVirtualTouch) {
      using enum pointer_action_e;
      constexpr auto name = L"\\??\\VIRTUAL_DIGITIZER";
      const pointer_redirections_t unprotected { false, false };
      const pointer_redirections_t redirected { true, false };
      EXPECT_EQ(unprotected.classify(POINTER_DEVICE_TYPE_TOUCH, name), warn_virtual_touch);
      EXPECT_EQ(redirected.classify(POINTER_DEVICE_TYPE_TOUCH, name), covered);
      EXPECT_EQ(unprotected.classify(POINTER_DEVICE_TYPE_EXTERNAL_PEN, name), reject);
      EXPECT_EQ(unprotected.classify(POINTER_DEVICE_TYPE_INTEGRATED_PEN, name), reject);
      EXPECT_EQ(unprotected.classify(POINTER_DEVICE_TYPE_MAX, name), reject);
      EXPECT_EQ(unprotected.classify(POINTER_DEVICE_TYPE_TOUCH, L""), reject);
      EXPECT_EQ(unprotected.classify(POINTER_DEVICE_TYPE_TOUCH, L"VIRTUAL_DIGITIZER"), reject);
      EXPECT_EQ(unprotected.classify(POINTER_DEVICE_TYPE_TOUCH, L"\\??\\VIRTUAL_DIGITIZER_2"), reject);
    }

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

    TEST(PrivacyScreenLayout, ArtworkUsesPhysicalOutputsOnly) {
      using namespace display_device;
      device_info_map_t devices;
      devices["vdd"] = { "virtual", "Zako HDR", device_state_e::primary, hdr_state_e::disabled, false };
      EXPECT_TRUE(select_artwork_display(devices, "").empty());
      devices["secondary"] = { "physical", "Monitor", device_state_e::active, hdr_state_e::disabled, true };
      EXPECT_EQ(select_artwork_display(devices, ""), "secondary");
      EXPECT_TRUE(select_artwork_display(devices, "vdd").empty());
      EXPECT_TRUE(select_artwork_display(devices, "disconnected").empty());
      devices["primary"] = { "physical2", "Monitor", device_state_e::primary, hdr_state_e::disabled, true };
      EXPECT_EQ(select_artwork_display(devices, ""), "primary");
      EXPECT_EQ(select_artwork_display(devices, "secondary"), "secondary");
    }

    constexpr bounds_t vdd { 0, 0, 2560, 1440 };

    TEST(PrivacyScreenLayout, FitsWideArtOnPortraitAndUltrawideScreens) {
      EXPECT_EQ(fit_picture(1920, 1080, 1080, 1920), (bounds_t { 0, 656, 1080, 1263 }));
      EXPECT_EQ(fit_picture(1920, 1080, 3440, 1440), (bounds_t { 440, 0, 3000, 1440 }));
      EXPECT_EQ(fit_picture(1920, 1080, 3840, 2160), (bounds_t { 0, 0, 3840, 2160 }));
    }

    TEST(PrivacyScreenLayout, OnlyTakesAnUnrestrictedCursorAndYieldsToGames) {
      constexpr bounds_t desktop { -1920, 0, 2560, 1440 };
      constexpr bounds_t game { 300, 100, 1500, 900 };
      EXPECT_EQ(cursor_clip_action(desktop, desktop, vdd, false), cursor_clip_e::confine_to_capture);
      EXPECT_EQ(cursor_clip_action(vdd, desktop, vdd, true), cursor_clip_e::session_limit);
      EXPECT_EQ(cursor_clip_action(vdd, desktop, vdd, false), cursor_clip_e::game_limit);
      EXPECT_EQ(cursor_clip_action(game, desktop, vdd, true), cursor_clip_e::game_limit);
      EXPECT_EQ(cursor_clip_action(vdd, vdd, vdd, false), cursor_clip_e::game_limit);
    }
  }  // namespace
}  // namespace platf::privacy_screen::detail
