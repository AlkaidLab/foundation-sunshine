/**
 * @file tests/unit/test_portal_paths.cpp
 * @brief Unit tests for the portal Request/Session path derivation.
 */
#include <string>

#include <gtest/gtest.h>

#include "src/platform/linux/portal_paths.h"

using namespace platf::linux_portal;

TEST(PortalPaths, EscapesUniqueName) {
  ASSERT_EQ(escaped_sender(":1.538"), "1_538");
  ASSERT_EQ(escaped_sender(":1.42"), "1_42");
}

TEST(PortalPaths, RejectsNamesThatAreNotUniqueNames) {
  ASSERT_TRUE(escaped_sender("").empty());
  ASSERT_TRUE(escaped_sender("org.example.Service").empty());
}

TEST(PortalPaths, AcceptsPortalTokens) {
  ASSERT_TRUE(valid_call_token("sunshine_portal_probe"));
  ASSERT_TRUE(valid_call_token("A0_b9"));
}

TEST(PortalPaths, RejectsTokensThatCannotLiveInAPath) {
  ASSERT_FALSE(valid_call_token(""));
  ASSERT_FALSE(valid_call_token("a-b"));
  ASSERT_FALSE(valid_call_token("a.b"));
  ASSERT_FALSE(valid_call_token("a/b"));
  ASSERT_FALSE(valid_call_token("a b"));
}

TEST(PortalPaths, RequestPathMatchesWhatThePortalReturns) {
  // Observed on this box: sender :1.540 with handle_token sunshine_portal_probe produced
  // /org/freedesktop/portal/desktop/request/1_540/sunshine_portal_probe.
  ASSERT_EQ(request_path(":1.540", "sunshine_portal_probe"),
    "/org/freedesktop/portal/desktop/request/1_540/sunshine_portal_probe");
}

TEST(PortalPaths, SessionPathMatchesWhatThePortalReturns) {
  // Observed on this box: the same sender with session_handle_token
  // sunshine_portal_probe_session produced
  // /org/freedesktop/portal/desktop/session/1_540/sunshine_portal_probe_session.
  ASSERT_EQ(session_path(":1.540", "sunshine_portal_probe_session"),
    "/org/freedesktop/portal/desktop/session/1_540/sunshine_portal_probe_session");
}

TEST(PortalPaths, UnusableInputsGiveNoPath) {
  ASSERT_TRUE(request_path("org.example.Service", "token").empty());
  ASSERT_TRUE(request_path(":1.540", "bad token").empty());
  ASSERT_TRUE(session_path(":1.540", "").empty());
}
