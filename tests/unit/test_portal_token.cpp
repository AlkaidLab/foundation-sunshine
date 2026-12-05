/**
 * @file tests/unit/test_portal_token.cpp
 * @brief Tests for the ScreenCast restore-token storage helpers.
 */
#include "../../src/platform/linux/portal_token.h"

#include <filesystem>
#include <string>

#include <gtest/gtest.h>

namespace {
  namespace fs = std::filesystem;
  using platf::linux_portal::restore_token_path;
  using platf::linux_portal::valid_restore_token;

  TEST(PortalToken, AcceptsAShortOpaqueString) {
    EXPECT_TRUE(valid_restore_token("abc-DEF_123"));
    EXPECT_TRUE(valid_restore_token(std::string(4096, 'x')));
  }

  TEST(PortalToken, RejectsEmptyOversizedAndControlCharacters) {
    EXPECT_FALSE(valid_restore_token(""));
    EXPECT_FALSE(valid_restore_token(std::string(4097, 'x')));
    EXPECT_FALSE(valid_restore_token("token\nwith newline"));
    EXPECT_FALSE(valid_restore_token(std::string("nul\0byte", 8)));
    EXPECT_FALSE(valid_restore_token("del\x7f"));
  }

  TEST(PortalToken, PathStaysInsideTheAppdataDirectory) {
    const fs::path appdata { "/tmp/appdata" };

    const auto monitor = restore_token_path(appdata, "monitor");
    EXPECT_EQ(monitor, appdata / "portal_restore_token_monitor");

    const auto window = restore_token_path(appdata, "window");
    EXPECT_EQ(window, appdata / "portal_restore_token_window");
  }

  TEST(PortalToken, RejectsKeysThatCouldEscapeTheDirectory) {
    const fs::path appdata { "/tmp/appdata" };
    EXPECT_TRUE(restore_token_path(appdata, "").empty());
    EXPECT_TRUE(restore_token_path(appdata, "../etc/passwd").empty());
    EXPECT_TRUE(restore_token_path(appdata, "monitor/../../x").empty());
    EXPECT_TRUE(restore_token_path(appdata, "Monitor").empty());
    EXPECT_TRUE(restore_token_path(appdata, "monitor ").empty());
  }
}  // namespace
