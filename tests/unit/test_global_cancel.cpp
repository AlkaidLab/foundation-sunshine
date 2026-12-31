#include "src/process.h"
#include "src/streaming/global_cancel.h"

#include "../tests_common.h"

using streaming::cancel_e;

TEST(GlobalCancel, TrayOnlyClosesStreamLaunchesWithoutANewSessionStarting) {
  using proc::launch_origin_e;
  EXPECT_FALSE(proc::can_terminate_from_tray(launch_origin_e::standalone, false));
  EXPECT_FALSE(proc::can_terminate_from_tray(launch_origin_e::standalone, true));
  EXPECT_FALSE(proc::can_terminate_from_tray(launch_origin_e::stream, true));
  EXPECT_TRUE(proc::can_terminate_from_tray(launch_origin_e::stream, false));
}

TEST(GlobalCancel, ManualCancelOverridesPendingAutoEnd) {
  for (auto automatic : { cancel_e::auto_keep, cancel_e::auto_terminate }) {
    streaming::global_cancel_t cancel;
    EXPECT_TRUE(cancel.submit(automatic));
    EXPECT_FALSE(cancel.unconditional());
    EXPECT_FALSE(cancel.submit(cancel_e::tray));
    EXPECT_TRUE(cancel.unconditional());
    EXPECT_EQ(cancel.finish(), cancel_e::tray);
  }
}

TEST(GlobalCancel, ManualCancelAfterFailedPredicateGetsAnotherTask) {
  streaming::global_cancel_t cancel;
  ASSERT_TRUE(cancel.submit(cancel_e::auto_keep));
  ASSERT_FALSE(cancel.unconditional());
  ASSERT_FALSE(cancel.submit(cancel_e::tray));
  const auto result = cancel.finish();
  ASSERT_TRUE(cancel.retry_skipped(cancel_e::auto_keep, result));
  EXPECT_TRUE(cancel.submit(result));
  EXPECT_TRUE(cancel.unconditional());
  EXPECT_EQ(cancel.finish(), cancel_e::tray);
}

TEST(GlobalCancel, ResumeSupersedesAutoEndEvenWhenItWouldTerminateTheApp) {
  streaming::global_cancel_t cancel;
  EXPECT_TRUE(cancel.submit(cancel_e::auto_terminate));
  EXPECT_FALSE(cancel.unconditional());
  EXPECT_FALSE(cancel.retry_skipped(cancel_e::auto_terminate, cancel.finish()));
  EXPECT_TRUE(cancel.submit(cancel_e::auto_keep));
  EXPECT_EQ(cancel.finish(), cancel_e::auto_keep);
}

TEST(GlobalCancel, ExplicitClientQuitRetainsItsOriginalSemantics) {
  streaming::global_cancel_t cancel;
  EXPECT_TRUE(cancel.submit(cancel_e::tray));
  EXPECT_FALSE(cancel.submit(cancel_e::client));
  EXPECT_EQ(cancel.finish(), cancel_e::client);
  EXPECT_TRUE(cancel.submit(cancel_e::tray));
  EXPECT_FALSE(cancel.submit(cancel_e::auto_terminate));
  EXPECT_EQ(cancel.finish(), cancel_e::tray);
}
