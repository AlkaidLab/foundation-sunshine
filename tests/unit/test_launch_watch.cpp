#include "src/launch_watch.h"

#include <gtest/gtest.h>

#include <future>
#include <vector>

namespace {
  using namespace std::chrono_literals;
  using launch_watch::monitor_t;

  TEST(LaunchWatch, FastRequestsAndUnrelatedThreadsStaySilent) {
    std::vector<std::string> lines;
    {
      monitor_t monitor([&](const auto &line) { lines.push_back(line); }, 1min);
      for (auto op : { "launch", "resume" }) {
        monitor_t::request_t request(monitor, op);
        launch_watch::mark("display_config");
        {
          launch_watch::stage_t audio("audio_init");
          EXPECT_STREQ(launch_watch::mark("steam_audio_install"), "audio_init");
          std::thread other([] { EXPECT_EQ(launch_watch::mark("unrelated"), nullptr); });
          other.join();
        }
        EXPECT_STREQ(launch_watch::mark("encoder_probe"), "display_config");
      }
      EXPECT_EQ(launch_watch::mark("outside"), nullptr);
    }
    EXPECT_TRUE(lines.empty());
  }

  TEST(LaunchWatch, ReportsPendingStageAndRepeatsWithoutRequestProgress) {
    std::promise<void> repeated;
    std::vector<std::string> lines;
    {
      monitor_t monitor([&](const auto &line) {
        lines.push_back(line);
        if (lines.size() == 2) repeated.set_value();
      }, 50ms, 100ms);
      monitor_t::request_t request(monitor, "resume");
      launch_watch::mark("encoder_probe");
      EXPECT_EQ(repeated.get_future().wait_for(10s), std::future_status::ready);
    }
    ASSERT_GE(lines.size(), 2u);
    for (auto &line : lines) {
      EXPECT_NE(line.find("op=resume stage=encoder_probe"), std::string::npos);
      EXPECT_NE(line.find("late_ms="), std::string::npos);
    }
    EXPECT_NE(lines[1].find("state=pending"), std::string::npos);
#ifdef _WIN32
    EXPECT_NE(lines[1].find("request_cpu_ms="), std::string::npos);
    EXPECT_NE(lines[1].find("memory_pct="), std::string::npos);
#endif
  }

  TEST(LaunchWatch, SlowSinkDoesNotBlockRequestsOrLoseAMissedDeadline) {
    std::promise<void> entered;
    std::promise<void> release;
    auto resume = release.get_future();
    std::vector<std::string> lines;
    {
      monitor_t monitor([&](const auto &line) {
        lines.push_back(line);
        if (lines.size() == 1) {
          entered.set_value();
          resume.wait_for(10s);
        }
      }, 50ms, 1min);
      {
        monitor_t::request_t request(monitor, "launch");
        ASSERT_EQ(entered.get_future().wait_for(10s), std::future_status::ready);
      }
      {
        monitor_t::request_t request(monitor, "resume");
        launch_watch::mark("app_spawn");
        std::this_thread::sleep_for(100ms);
      }
      release.set_value();
    }
    ASSERT_EQ(lines.size(), 2u);
    EXPECT_NE(lines.back().find("id=2 op=resume stage=app_spawn"), std::string::npos);
    EXPECT_NE(lines.back().find("state=ended_before_sample"), std::string::npos);
  }
}  // namespace
