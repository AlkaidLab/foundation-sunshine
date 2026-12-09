#include "src/nvhttp/idle_resume.h"
#include <gtest/gtest.h>

namespace {
  using nvhttp::idle_resume::resolve;

  TEST(IdleResume, ExplicitTargetNeverFallsBackToDesktop) {
    EXPECT_EQ(resolve("42", {}).id, 42);
    for (const auto bad : {"", "0", "-1", "3abc", "2147483648"}) {
      EXPECT_EQ(resolve(bad, {}).status, 400);
    }
  }

  TEST(IdleResume, RequiresOneRecognizableDesktopWithoutStartupProgram) {
    std::vector<proc::ctx_t> apps(1);
    auto &app = apps.front();
    app.name = "Desktop";
    app.id = "17";
    app.image_path = "desktop.png";
    EXPECT_EQ(resolve(std::nullopt, apps).id, 17);
    app.cmd = "game.exe";
    EXPECT_EQ(resolve(std::nullopt, apps).status, 503);
    app.cmd.clear();
    app.detached.push_back("launcher.exe");
    EXPECT_EQ(resolve(std::nullopt, apps).status, 503);
    app.detached.clear();
    auto copy = app;
    apps.push_back(copy);
    EXPECT_EQ(resolve(std::nullopt, apps).status, 503);
    apps.back().default_id = "desktop";
    apps.back().id = "29";
    EXPECT_EQ(resolve(std::nullopt, apps).id, 29);
    apps.front().id = apps.back().id;
    apps.front().cmd = "other.exe";
    EXPECT_EQ(resolve(std::nullopt, apps).status, 503);
    EXPECT_EQ(resolve(std::nullopt, {}).status, 503);
  }
}
