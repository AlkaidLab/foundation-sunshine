/**
 * @file tests/unit/test_mic_status.cpp
 */
#include <gtest/gtest.h>

#include "src/platform/linux/mic_status.h"

TEST(MicStateWord, ErrorBeatsEverything) {
  EXPECT_STREQ(platf::linux_mic_state_word(false, true, true), "error");
  EXPECT_STREQ(platf::linux_mic_state_word(true, true, true), "error");
}

TEST(MicStateWord, DisabledBeatsActive) {
  EXPECT_STREQ(platf::linux_mic_state_word(true, true, false), "disabled");
  EXPECT_STREQ(platf::linux_mic_state_word(true, false, false), "disabled");
}

TEST(MicStateWord, CreatedDeviceIsActive) {
  EXPECT_STREQ(platf::linux_mic_state_word(false, true, false), "active");
}

TEST(MicStateWord, NothingCreatedIsAbsent) {
  EXPECT_STREQ(platf::linux_mic_state_word(false, false, false), "absent");
}
