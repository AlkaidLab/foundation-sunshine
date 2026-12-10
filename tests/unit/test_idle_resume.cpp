#include "src/nvhttp/idle_resume.h"
#include <gtest/gtest.h>

TEST(IdleResume, AcceptsOnlyPositiveGameStreamAppIds) {
  using nvhttp::idle_resume::parse_app_id;
  EXPECT_EQ(parse_app_id("00042"), 42);
  EXPECT_EQ(parse_app_id("2147483647"), 2147483647);
  for (const auto bad : {"", "0", "-1", "3abc", "2147483648"}) {
    EXPECT_FALSE(parse_app_id(bad));
  }
}
