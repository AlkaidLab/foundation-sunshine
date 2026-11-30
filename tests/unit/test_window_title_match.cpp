/**
 * @file tests/unit/test_window_title_match.cpp
 * @brief Unit tests for the X11 window title scorer.
 */
#include <string>

#include <gtest/gtest.h>

#include "src/platform/linux/window_title_match.h"

using namespace window_match;

TEST(WindowTitleMatch, ExactTitleWins) {
  ASSERT_EQ(title_score("KiCad", "KiCad"), 100);
}

TEST(WindowTitleMatch, MatchIsCaseInsensitive) {
  ASSERT_EQ(title_score("kicad", "KiCad"), 100);
}

TEST(WindowTitleMatch, PrefixBeatsSubstring) {
  ASSERT_EQ(title_score("Firefox", "Firefox — Wikipedia"), 80);
  ASSERT_EQ(title_score("Wikipedia", "Firefox — Wikipedia"), 60);
}

TEST(WindowTitleMatch, EveryWordMatchesInAnyOrder) {
  ASSERT_EQ(title_score("wikipedia firefox", "Firefox — Wikipedia"), 40);
  ASSERT_EQ(title_score("firefox wikipedia", "Firefox — Wikipedia"), 40);
}

TEST(WindowTitleMatch, MissingWordIsNoMatch) {
  ASSERT_EQ(title_score("firefox chrome", "Firefox — Wikipedia"), 0);
}

TEST(WindowTitleMatch, EmptyInputsScoreZero) {
  ASSERT_EQ(title_score("", "Firefox"), 0);
  ASSERT_EQ(title_score("Firefox", ""), 0);
}

TEST(WindowTitleMatch, PrefixAndWordMatchesAreRanked) {
  // "fire" starts "Firefox", so it is a prefix hit, not an exact one.
  ASSERT_EQ(title_score("fire", "Firefox"), 80);
  // Every requested word occurs ("fox", and "fire" inside "firefox").
  ASSERT_EQ(title_score("fox fire", "Firefox"), 40);
}
