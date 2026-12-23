#include "src/launch_watch.h"

#include <gtest/gtest.h>

#include <fstream>
#include <future>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace {
  using namespace std::chrono_literals;
  using launch_watch::monitor_t;

  class LaunchWatchLog: public testing::Test {
  protected:
    const std::filesystem::path dir = std::filesystem::temp_directory_path() /
      ("launch-watch-" + std::to_string(launch_watch::clock_t::now().time_since_epoch().count()));
    const std::filesystem::path main = dir / "sunshine.log";
    const std::filesystem::path log = dir / "sunshine.log.launch-watch";
    bool owned = false;

    void SetUp() override {
      owned = std::filesystem::create_directory(dir);
      ASSERT_TRUE(owned);
    }

    void TearDown() override {
      if (owned) {
        std::filesystem::remove(log);
        std::filesystem::remove(main);
        std::filesystem::remove(dir);
      }
    }

    static std::string contents(const std::filesystem::path &path) {
      std::ifstream in(path);
      return { std::istreambuf_iterator<char>(in), {} };
    }
  };

  TEST_F(LaunchWatchLog, FiltersBeforeOpeningAndLeavesMainLogAlone) {
    std::ofstream(main) << "unchanged";
    const auto warnings = launch_watch::local_log(main, 3);
    warnings(false, "filtered");
    launch_watch::local_log(main, 4)(true, "filtered");
    EXPECT_FALSE(std::filesystem::exists(log));
    warnings(true, "slow");
    launch_watch::local_log(main, 2)(false, "pending");
    const auto text = contents(log);
    EXPECT_NE(text.find("Warning: slow\n"), std::string::npos);
    EXPECT_NE(text.find("Info: pending\n"), std::string::npos);
    EXPECT_EQ(text.find("filtered"), std::string::npos);
    EXPECT_EQ(contents(main), "unchanged");
  }

  TEST_F(LaunchWatchLog, LimitsSizeAndNeverFallsBackToMainLog) {
    launch_watch::local_log(main, 2)(false, "old");
    std::filesystem::resize_file(log, 1024 * 1024);
    const auto sink = launch_watch::local_log(main, 2);
    sink(true, "newest");
    EXPECT_LT(std::filesystem::file_size(log), 128u);
    EXPECT_NE(contents(log).find("newest"), std::string::npos);
    std::filesystem::remove(log);
    std::filesystem::create_directory(log);
    sink(true, "unwritable");
    EXPECT_FALSE(std::filesystem::exists(main));
  }

  TEST_F(LaunchWatchLog, PreservesReservedAndUnrecognizedFiles) {
    launch_watch::local_log(main, 2, dir / "." / log.filename())(true, "reserved");
    EXPECT_FALSE(std::filesystem::exists(log));
    const auto sink = launch_watch::local_log(main, 2, dir / "state.json");
    for (const auto &original : { std::string(), std::string("{}"), std::string(1024 * 1024, 'x') }) {
      std::ofstream(log) << original;
      sink(true, "ignored");
      EXPECT_EQ(contents(log), original);
    }
  }

  TEST_F(LaunchWatchLog, ReservesSeparateCredentialsBeforeAndAfterInitialization) {
    const auto state = dir / "state.json";
    const auto sink = launch_watch::local_log(main, 2, state, dir / "." / log.filename());
    sink(true, "before setup");
    EXPECT_FALSE(std::filesystem::exists(log));
#ifdef _WIN32
    launch_watch::local_log(main, 2, state, dir / "SUNSHINE.LOG.LAUNCH-WATCH")(false, "case alias");
    EXPECT_FALSE(std::filesystem::exists(log));
#endif
    std::ofstream(log) << "{}";
    sink(true, "after setup");
    EXPECT_EQ(contents(log), "{}");
  }

  TEST_F(LaunchWatchLog, FailedCreationRetriesWithoutAdoptingPartialFiles) {
    const auto nested = dir / "nested";
    const auto sink = launch_watch::local_log(nested / main.filename(), 2);
    sink(false, "missing directory");
    EXPECT_FALSE(std::filesystem::exists(nested));
    std::filesystem::create_directory(nested);
    const auto target = nested / log.filename();
    sink(true, "retry");
    EXPECT_TRUE(contents(target).starts_with("# Sunshine Launch Watch v1\n"));
    EXPECT_NE(contents(target).find("Warning: retry"), std::string::npos);
    std::filesystem::remove(target);
    std::filesystem::remove(nested);
  }

#ifdef _WIN32
  TEST_F(LaunchWatchLog, FailedAtomicReplacementPreservesOldLogAndRetries) {
    const auto sink = launch_watch::local_log(main, 2);
    sink(false, "keep");
    std::filesystem::resize_file(log, 1024 * 1024);
    const auto original = contents(log);
    // Allow read/write but prevent replacing the existing directory entry.
    const auto reader = CreateFileW(log.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    nullptr, OPEN_EXISTING, 0, nullptr);
    ASSERT_NE(reader, INVALID_HANDLE_VALUE);
    sink(true, "blocked");
    CloseHandle(reader);
    EXPECT_TRUE(contents(log) == original);
    for (const auto &entry : std::filesystem::directory_iterator(dir)) EXPECT_EQ(entry.path(), log);
    sink(true, "retry");
    const auto text = contents(log);
    EXPECT_TRUE(text.starts_with("# Sunshine Launch Watch v1\n"));
    EXPECT_NE(text.find("Warning: retry"), std::string::npos);
    EXPECT_EQ(text.find("keep"), std::string::npos);
  }
#endif

  TEST_F(LaunchWatchLog, DoesNotWriteThroughHardLinkToMainLog) {
    std::ofstream(main) << "original";
    std::error_code ec;
    std::filesystem::create_hard_link(main, log, ec);
    if (ec) GTEST_SKIP() << ec.message();
    launch_watch::local_log(main, 2)(true, "ignored");
    EXPECT_EQ(contents(main), "original");
  }

  TEST(LaunchWatch, RejectsReusedThreadAndRestartedStage) {
    const auto now = launch_watch::clock_t::now();
    const launch_watch::snapshot_t sample { 1, "launch", "audio_init", now, now, now + 2s, 42 };
    auto active = sample;
    EXPECT_TRUE(sample.matches(active));
    ++active.id;
    EXPECT_FALSE(sample.matches(active));
    active = sample;
    active.since += 1ms;
    EXPECT_FALSE(sample.matches(active));
    active = sample;
    active.stage = "encoder_probe";
    EXPECT_FALSE(sample.matches(active));
  }

  TEST(LaunchWatch, FastRequestsAndUnrelatedThreadsStaySilent) {
    std::vector<std::string> lines;
    {
      monitor_t monitor([&](bool, const auto &line) { lines.push_back(line); }, 1min);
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

  TEST(LaunchWatch, ReportsInfoThenWarningWithoutThreadIdentifiers) {
    std::promise<void> repeated;
    std::vector<std::string> lines;
    std::vector<bool> warnings;
    {
      monitor_t monitor([&](bool warn, const auto &line) {
        lines.push_back(line);
        warnings.push_back(warn);
        if (lines.size() == 2) repeated.set_value();
      }, 100ms, 2s);
      monitor_t::request_t request(monitor, "resume");
      launch_watch::mark("encoder_probe");
      EXPECT_EQ(repeated.get_future().wait_for(10s), std::future_status::ready);
    }
    ASSERT_GE(lines.size(), 2u);
    EXPECT_FALSE(warnings.front());
    EXPECT_TRUE(warnings[1]);
    for (auto &line : lines) {
      EXPECT_NE(line.find("op=resume stage=encoder_probe"), std::string::npos);
      EXPECT_NE(line.find("late_ms="), std::string::npos);
      EXPECT_EQ(line.find("tid="), std::string::npos);
    }
#ifdef _WIN32
    EXPECT_NE(lines[1].find("request_cpu_ms="), std::string::npos);
    EXPECT_NE(lines[1].find("memory_pct="), std::string::npos);
#endif
  }

  struct gate_t {
    std::promise<void> entered;
    std::promise<void> release;
    std::promise<void> done;
    std::promise<std::string> missed;
  };

  auto
  stalled_sink(std::shared_ptr<gate_t> gate) {
    return [gate, first = true](bool, const std::string &line) mutable {
      if (first) {
        first = false;
        gate->entered.set_value();
        gate->release.get_future().wait_for(10s);
        gate->done.set_value();
      } else {
        gate->missed.set_value(line);
      }
    };
  }

  TEST(LaunchWatch, SlowSinkDoesNotBlockRequestsOrLoseAMissedDeadline) {
    auto gate = std::make_shared<gate_t>();
    monitor_t monitor(stalled_sink(gate), 50ms, 1min);
    {
      monitor_t::request_t request(monitor, "launch");
      ASSERT_EQ(gate->entered.get_future().wait_for(10s), std::future_status::ready);
    }
    {
      monitor_t::request_t request(monitor, "resume");
      launch_watch::mark("app_spawn");
      std::this_thread::sleep_for(100ms);
    }
    gate->release.set_value();
    auto missed = gate->missed.get_future();
    ASSERT_EQ(missed.wait_for(5s), std::future_status::ready);
    auto line = missed.get();
    EXPECT_NE(line.find("id=2 op=resume stage=app_spawn"), std::string::npos);
    EXPECT_NE(line.find("state=ended_before_sample"), std::string::npos);
    EXPECT_EQ(line.find("request_cpu_ms"), std::string::npos);
  }

  TEST(LaunchWatch, ShutdownReleasesBlockedWorkerWithOwnedState) {
    auto gate = std::make_shared<gate_t>();
    auto monitor = std::make_unique<monitor_t>(stalled_sink(gate), 50ms, 1min);
    {
      monitor_t::request_t request(*monitor, "launch");
      ASSERT_EQ(gate->entered.get_future().wait_for(10s), std::future_status::ready);
    }
    const auto start = std::chrono::steady_clock::now();
    monitor.reset();
    EXPECT_LT(std::chrono::steady_clock::now() - start, 1s);
    gate->release.set_value();
    EXPECT_EQ(gate->done.get_future().wait_for(5s), std::future_status::ready);
  }
}  // namespace
