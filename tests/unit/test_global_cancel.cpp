#include "src/streaming/global_cancel.h"

#include "../tests_common.h"

TEST(GlobalCancel, ManualCancelOverridesPendingAutoEnd) {
  for (bool terminate : { false, true }) {
    streaming::global_cancel_t cancel;
    EXPECT_TRUE(cancel.submit(true, terminate));
    EXPECT_FALSE(cancel.unconditional());
    EXPECT_FALSE(cancel.submit(false, true));
    EXPECT_TRUE(cancel.unconditional());
    const auto result = cancel.finish(false);
    EXPECT_TRUE(result.terminate_app);
    EXPECT_FALSE(result.retry_manual);
  }
}

TEST(GlobalCancel, ManualCancelAfterFailedPredicateGetsAnotherTask) {
  streaming::global_cancel_t cancel;
  ASSERT_TRUE(cancel.submit(true, false));
  ASSERT_FALSE(cancel.unconditional());
  ASSERT_FALSE(cancel.submit(false, true));
  const auto result = cancel.finish(true);
  ASSERT_TRUE(result.retry_manual);
  EXPECT_TRUE(result.terminate_app);
  EXPECT_TRUE(cancel.submit(false, result.terminate_app));
  EXPECT_TRUE(cancel.unconditional());
  EXPECT_FALSE(cancel.finish(false).retry_manual);
}

TEST(GlobalCancel, ResumeSupersedesAutoEndEvenWhenItWouldTerminateTheApp) {
  streaming::global_cancel_t cancel;
  EXPECT_TRUE(cancel.submit(true, true));
  EXPECT_FALSE(cancel.unconditional());
  EXPECT_FALSE(cancel.finish(true).retry_manual);
  EXPECT_TRUE(cancel.submit(true, false));
  EXPECT_FALSE(cancel.finish(false).terminate_app);
}
