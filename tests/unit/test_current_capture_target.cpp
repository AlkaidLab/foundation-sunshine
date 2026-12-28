#include "src/streaming/capture_target.h"
#include "src/platform/windows/display_device/rotation_path.h"

#include <gtest/gtest.h>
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

  TEST(CurrentCaptureTarget, StopAndCommitAreSerialized) {
    capture_target_t target;
    target.set("DISPLAY1", "{selected}");
    auto alive = std::make_shared<std::atomic_bool>(true);
    auto pending = target.rotation();
    auto other = target.rotation();
    {
      auto stop = target.lock_for_stop();
      EXPECT_FALSE(std::async(std::launch::async, [&] { return pending.pin(target, alive); }).get());
    }
    ASSERT_TRUE(pending.pin(target, alive));
    EXPECT_FALSE(std::async(std::launch::async, [&] { return other.pin(target, alive); }).get());
    pending.lock = {};
    {
      auto stop = target.lock_for_stop();
      alive->store(false);
    }
    EXPECT_FALSE(other.pin(target, alive));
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
