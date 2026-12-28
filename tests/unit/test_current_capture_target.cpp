#include "src/streaming/capture_target.h"
#include "src/platform/windows/display_device/rotation_path.h"

#include <gtest/gtest.h>
#include <chrono>
#include <future>

namespace {
  using namespace streaming;

  TEST(CurrentCaptureTarget, TracksLatestPublishedDisplay) {
    capture_target_t target;
    EXPECT_TRUE(target.display_name().empty());
    target.set("DISPLAY2");
    EXPECT_EQ(target.display_name(), "DISPLAY2");
    target.set("DISPLAY3");
    EXPECT_EQ(target.display_name(), "DISPLAY3");
  }

  TEST(CurrentCaptureTarget, RotationRequiresTheSameLivePublication) {
    const auto alive = std::make_shared<std::atomic_bool>(true);
    capture_target_t target;
    EXPECT_FALSE(target.rotation().pin(target, alive));
    target.set("DISPLAY1", "{first}");
    {
      auto previous = target.rotation();
      target.set("DISPLAY2", "{second}");
      target.set("DISPLAY1", "{first}");
      EXPECT_FALSE(previous.pin(target, alive));
    }
    {
      auto current = target.rotation();
      EXPECT_EQ(current.device_id, "{first}");
      ASSERT_TRUE(current.pin(target, alive));
      alive->store(false);
      EXPECT_FALSE(current.pin(target, alive));
    }
    target.set("DISPLAY1", "{replacement}");
    EXPECT_FALSE(target.rotation().pin(target, nullptr));
  }

  TEST(CurrentCaptureTarget, DuplicateRawSourceIsRejectedEvenWithoutMonitorMetadata) {
    struct path_t {
      struct {
        unsigned id;
        struct {
          unsigned LowPart;
          int HighPart;
        } adapterId;
      } sourceInfo;
    };
    using display_device::w_utils::unique_rotation_source;
    std::vector<path_t> paths { { { 1, { 1, 0 } } }, { { 1, { 2, 0 } } } };
    EXPECT_TRUE(unique_rotation_source(paths.front(), paths));
    paths.push_back(paths.front());
    EXPECT_FALSE(unique_rotation_source(paths.front(), paths));
  }

  TEST(CurrentCaptureTarget, StopRevokesNewRequestsWhileTeardownDrainsPinnedWrite) {
    capture_target_t target;
    target.set("DISPLAY1", "{selected}");
    auto alive = std::make_shared<std::atomic_bool>(true);
    auto pending = target.rotation();
    auto other = target.rotation();
    ASSERT_TRUE(pending.pin(target, alive));
    EXPECT_FALSE(std::async(std::launch::async, [&] { return other.pin(target, alive); }).get());
    alive->store(false);
    EXPECT_FALSE(pending.pin(target, alive));
    std::promise<void> started;
    auto running = started.get_future();
    auto drain = std::async(std::launch::async, [&] {
      started.set_value();
      target.clear();
    });
    // Use nonfatal assertions until the pin is released: the future joins on destruction.
    EXPECT_EQ(running.wait_for(std::chrono::seconds(3)), std::future_status::ready);
    EXPECT_EQ(drain.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout);
    pending.lock = {};
    EXPECT_EQ(drain.wait_for(std::chrono::seconds(3)), std::future_status::ready);
    drain.get();
    EXPECT_TRUE(target.display_name().empty());
    EXPECT_FALSE(other.pin(target, alive));
  }

  TEST(CurrentCaptureTarget, RetryMissingMetadataOnlyForTheSamePublication) {
    capture_target_t target;
    target.set("DISPLAY1");
    auto before = target.rotation();
    EXPECT_TRUE(target.rotation([](const auto &) { return std::string {}; }).device_id.empty());
    auto recovered = target.rotation([](const auto &) { return std::string { "{selected}" }; });
    EXPECT_EQ(recovered.device_id, "{selected}");
    EXPECT_EQ(recovered.generation, before.generation);
    EXPECT_EQ(target.rotation().device_id, "{selected}");
    target.clear();
    auto alive = std::make_shared<std::atomic_bool>(true);
    EXPECT_FALSE(recovered.pin(target, alive));
    EXPECT_FALSE(target.rotation().pin(target, alive));
    target.set("DISPLAY1");
    const auto stale = target.rotation([&](const auto &) {
      target.clear();
      target.set("DISPLAY1", "{replacement}");
      return std::string { "{old}" };
    });
    EXPECT_TRUE(stale.device_id.empty());
    EXPECT_EQ(target.rotation().device_id, "{replacement}");
  }

  TEST(CurrentCaptureSelection, UsesCertificateIdentityAndOnlyRunningVideoSessions) {
    auto actual = std::make_shared<capture_target_t>();
    auto other = std::make_shared<capture_target_t>();
    auto alive = std::make_shared<std::atomic_bool>(true);
    const std::vector<capture_session_t> sessions {
      { "cert-B", true, false, other },
      { "cert-A", false, false, other },
      { "cert-A", true, true, other },
      { "cert-A", true, false, actual, alive },
    };
    const auto result = select_current_capture(sessions, "cert-A");
    EXPECT_TRUE(result.found);
    EXPECT_EQ(result.target, actual);
    ASSERT_EQ(result.display_request_alive, alive);
    alive->store(false);
    EXPECT_FALSE(result.display_request_alive->load());
  }

  TEST(CurrentCaptureSelection, NeverFallsBackToAnotherClient) {
    auto target = std::make_shared<capture_target_t>();
    const std::vector<capture_session_t> sessions {
      { "cert-B", true, false, target },
      { "", true, false, target },
      { "cert-A", false, false, target },
      { "cert-A", true, true, target },
    };
    EXPECT_FALSE(select_current_capture(sessions, "cert-A").found);
    EXPECT_FALSE(select_current_capture(sessions, "").found);
    EXPECT_FALSE(select_current_capture({}, "cert-A").found);
  }
}  // namespace
