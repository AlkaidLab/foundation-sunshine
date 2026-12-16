#include "src/display_device/deferred_mode.h"
#include "src/display_device/privacy_session.h"
#include "src/display_device/vdd_ownership.h"
#include "src/streaming/display_recovery.h"
#include "src/streaming/stream_lifecycle.h"

#include <future>
#include <gtest/gtest.h>
#include <map>
#include <memory>
#include <stdexcept>
#include <thread>

using physical_screen_mode_e = display_device::physical_screen_mode_e;

TEST(DisplayRecovery, IdleCaptureReleasesBeforeModeChangeAndReopensAfterwards) {
  using namespace std::chrono_literals;
  using capture = streaming::display_mode_gate_t::capture_t;
  streaming::display_mode_gate_t gate;
  auto owner = std::make_shared<std::atomic_bool>(true);
  display_device::deferred_mode_t mode { "client", "vdd", owner };
  auto backend = std::make_shared<capture>(gate);
  auto encoder = backend;
  auto change = std::async(std::launch::async, [&] {
    return mode.apply_when_released(gate, "client", "vdd", true, [&] {
      EXPECT_TRUE(gate.pending());
      EXPECT_FALSE(backend);
      EXPECT_FALSE(encoder);
      return true;
    });
  });
  // Poll exactly as on a static desktop. No producer frame is signalled.
  const auto deadline = std::chrono::steady_clock::now() + 1s;
  while (!gate.pending() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
  ASSERT_TRUE(gate.pending());
  backend.reset();
  auto reopen = std::async(std::launch::async, [&] {
    capture next(gate);
    return gate.generation();
  });
  EXPECT_EQ(reopen.wait_for(5ms), std::future_status::timeout);
  EXPECT_EQ(change.wait_for(0ms), std::future_status::timeout);
  encoder.reset();
  EXPECT_EQ(change.get(), display_device::deferred_mode_t::result_e::done);
  EXPECT_EQ(reopen.get(), 1u);
}

TEST(DisplayRecovery, BusyCaptureTimeoutNeverChangesModeOrBlocksFutureOpens) {
  streaming::display_mode_gate_t gate;
  streaming::display_mode_gate_t::capture_t busy(gate);
  EXPECT_FALSE(gate.try_change(std::chrono::milliseconds(1), [] { ADD_FAILURE(); return true; }));
  EXPECT_FALSE(gate.pending());
  streaming::display_mode_gate_t::capture_t another(gate);
  EXPECT_EQ(gate.generation(), 0u);
}

TEST(DisplayRecovery, DisconnectDuringReleaseCancelsModeChange) {
  using namespace std::chrono_literals;
  streaming::display_mode_gate_t gate;
  auto owner = std::make_shared<std::atomic_bool>(true);
  display_device::deferred_mode_t mode { "client", "vdd", owner };
  auto backend = std::make_unique<streaming::display_mode_gate_t::capture_t>(gate);
  auto result = std::async(std::launch::async, [&] {
    return mode.apply_when_released(gate, "client", "vdd", true, [] { ADD_FAILURE(); return true; });
  });
  const auto deadline = std::chrono::steady_clock::now() + 1s;
  while (!gate.pending() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
  EXPECT_TRUE(gate.pending());
  owner->store(false);
  backend.reset();
  EXPECT_EQ(result.get(), display_device::deferred_mode_t::result_e::stale);
  EXPECT_FALSE(gate.pending());
  EXPECT_EQ(gate.generation(), 0u);
}

TEST(DisplayRecovery, AnotherStreamCannotInheritPhysicalDisplayRequest) {
  streaming::display_mode_gate_t gate;
  auto owner = std::make_shared<std::atomic_bool>(true);
  display_device::deferred_mode_t mode { "client", "", owner };
  owner.reset();
  owner = std::make_shared<std::atomic_bool>(true);
  EXPECT_EQ(mode.apply_when_released(gate, "", "", true, [] { ADD_FAILURE(); return true; }), display_device::deferred_mode_t::result_e::stale);
  EXPECT_EQ(gate.generation(), 0u);
}

TEST(DisplayRecovery, ModeExceptionReleasesCaptureWithoutAdvancingGeneration) {
  streaming::display_mode_gate_t gate;
  auto fail = []() -> bool { throw std::runtime_error("mode change failed"); };
  EXPECT_THROW(gate.try_change(std::chrono::milliseconds(1), fail), std::runtime_error);
  ASSERT_FALSE(gate.pending());
  EXPECT_EQ(gate.generation(), 0u);
  streaming::display_mode_gate_t::capture_t reopened(gate);
}

TEST(DisplayRecovery, FailedWriteInvalidatesScaleEvenWhenNextReadMatches) {
  streaming::display_mode_gate_t gate;
  auto owner = std::make_shared<std::atomic_bool>(true);
  display_device::deferred_mode_t mode { "client", "vdd", owner };
  using result = display_device::deferred_mode_t::result_e;
  EXPECT_EQ(mode.apply_when_released(gate, "client", "vdd", true, [] { return false; }), result::retry);
  EXPECT_FALSE(gate.pending());
  EXPECT_EQ(gate.generation(), 1u);
  EXPECT_EQ(mode.apply_when_released(gate, "client", "vdd", false, [] { ADD_FAILURE(); return true; }), result::done);
  EXPECT_EQ(gate.generation(), 1u);
}

TEST(DisplayRecovery, UnlockSkipsReplacedClientsDevicesAndUnrequestedModes) {
  streaming::display_mode_gate_t gate;
  auto owner = std::make_shared<std::atomic_bool>(true);
  display_device::deferred_mode_t mode { "client", "vdd", owner };
  using result = display_device::deferred_mode_t::result_e;
  auto apply = []() { ADD_FAILURE(); return false; };
  EXPECT_EQ(mode.apply_when_released(gate, "other", "vdd", true, apply), result::stale);
  EXPECT_EQ(mode.apply_when_released(gate, "client", "replacement", true, apply), result::stale);
  EXPECT_EQ(mode.apply_when_released(gate, "client", "vdd", false, apply), result::done);
  EXPECT_EQ(gate.generation(), 0u);
}

TEST(DisplayRecovery, UnreadableModeRetriesWithoutInterruptingCapture) {
  streaming::display_mode_gate_t gate;
  auto owner = std::make_shared<std::atomic_bool>(true);
  display_device::deferred_mode_t mode { "client", "vdd", owner };
  using result = display_device::deferred_mode_t::result_e;
  auto unexpected = [] { ADD_FAILURE(); return false; };
  EXPECT_EQ(mode.apply_when_released(gate, "client", "vdd", std::nullopt, unexpected), result::retry);
  EXPECT_FALSE(gate.pending());
  EXPECT_EQ(gate.generation(), 0u);
  EXPECT_EQ(mode.attempts_left, 2);
  EXPECT_EQ(mode.apply_when_released(gate, "client", "vdd", true, [] { return std::nullopt; }), result::retry);
  EXPECT_EQ(gate.generation(), 0u);
  EXPECT_EQ(mode.apply_when_released(gate, "client", "vdd", true, [] { return true; }), result::done);
  EXPECT_EQ(gate.generation(), 1u);
}

TEST(DisplayRecovery, UnlockBoundsPhysicalDisplayModeFailures) {
  streaming::display_mode_gate_t gate;
  auto owner = std::make_shared<std::atomic_bool>(true);
  display_device::deferred_mode_t mode { "client", "", owner };
  using result = display_device::deferred_mode_t::result_e;
  auto apply = []() { return false; };
  EXPECT_EQ(mode.apply_when_released(gate, "", "", true, apply), result::retry);
  EXPECT_EQ(mode.apply_when_released(gate, "", "", true, apply), result::retry);
  EXPECT_EQ(mode.apply_when_released(gate, "", "", true, apply), result::failed);
}

TEST(PhysicalScreenMode, LaunchAndResumeAcceptOnlyOneKnownValueAndOmissionFollowsHost) {
  std::multimap<std::string, std::string> query;
  EXPECT_EQ(display_device::parse_physical_screen_mode(query), physical_screen_mode_e::follow_host);
  query.emplace("physicalScreenMode", "off");
  EXPECT_EQ(display_device::parse_physical_screen_mode(query), physical_screen_mode_e::off);
  query.emplace("physicalScreenMode", "artwork");
  EXPECT_FALSE(display_device::parse_physical_screen_mode(query));
  query.clear();
  query.emplace("physicalScreenMode", "artwork");
  EXPECT_EQ(display_device::parse_physical_screen_mode(query), physical_screen_mode_e::artwork);
  for (const auto *invalid : { "", "follow_host", "unknown" }) {
    query.clear();
    query.emplace("physicalScreenMode", invalid);
    EXPECT_FALSE(display_device::parse_physical_screen_mode(query));
  }
}

TEST(PhysicalScreenMode, HostArtworkReplacesOnlyAnExclusiveVddAndExplicitChoicesWin) {
  for (const bool exclusive_vdd : { false, true }) {
    for (const bool host_artwork : { false, true }) {
      EXPECT_EQ(display_device::streams_physical_artwork(physical_screen_mode_e::follow_host, host_artwork, exclusive_vdd, -1), host_artwork && exclusive_vdd);
      EXPECT_TRUE(display_device::streams_physical_artwork(physical_screen_mode_e::artwork, host_artwork, exclusive_vdd, -1));
      EXPECT_FALSE(display_device::streams_physical_artwork(physical_screen_mode_e::off, host_artwork, exclusive_vdd, -1));
    }
  }
}

TEST(PhysicalScreenMode, UnknownCombinationUsesHostPolicy) {
  for (int combination : { -2, 5, 99 }) {
    EXPECT_TRUE(display_device::streams_physical_artwork(physical_screen_mode_e::follow_host, true, true, combination));
    EXPECT_FALSE(display_device::streams_physical_artwork(physical_screen_mode_e::follow_host, false, true, combination));
    EXPECT_FALSE(display_device::streams_physical_artwork(physical_screen_mode_e::off, true, true, combination));
  }
}

TEST(PhysicalScreenMode, ExplicitClientCombinationTakesPrecedenceOverHostArtwork) {
  for (int combination : { 0, 1, 2, 3, 4 }) {
    EXPECT_FALSE(display_device::streams_physical_artwork(physical_screen_mode_e::follow_host, true, true, combination));
    EXPECT_TRUE(display_device::streams_physical_artwork(physical_screen_mode_e::artwork, false, false, combination));
  }
}

TEST(PhysicalScreenMode, ConcurrentClientsMayFollowOrShareTheVerifiedModeWithoutChangingIt) {
  display_device::privacy_session_t session;
  for (auto mode : { physical_screen_mode_e::off, physical_screen_mode_e::artwork }) {
    ASSERT_FALSE(session.allows(mode));
    auto ticket = session.begin(mode);
    EXPECT_TRUE(session.allows(physical_screen_mode_e::follow_host));
    EXPECT_EQ(session.allows(physical_screen_mode_e::off), mode == physical_screen_mode_e::off);
    EXPECT_EQ(session.allows(physical_screen_mode_e::artwork), mode == physical_screen_mode_e::artwork);
    EXPECT_TRUE(ticket->load());
    session.revoke();
  }
}

TEST(PrivacySession, DisplayLeaseKeepsPrivacyUntilTheLastOwnerAndRestoresEvenOnPause) {
  display_device::privacy_session_t privacy;
  streaming::stream_lifecycle_t lifecycle;
  std::vector<streaming::display_release_e> actions;
  auto ticket = lifecycle.begin_display([&](auto, auto action) { actions.push_back(action); });
  ticket->privacy = privacy.begin(physical_screen_mode_e::artwork);
  auto stream = lifecycle.current();
  ticket.reset();
  ASSERT_TRUE(privacy.acquire());
  stream->video_connected();
  stream->video_ended(1, streaming::display_release_e::pause);
  EXPECT_TRUE(actions.empty());
  stream.reset();
  EXPECT_FALSE(privacy.acquire());
  EXPECT_EQ(actions, (std::vector { streaming::display_release_e::restore }));
}

TEST(PrivacySession, ARevokedHandshakeCannotStartEvenAfterAnotherGenerationOpens) {
  display_device::privacy_session_t session;
  auto ticket = session.begin(physical_screen_mode_e::artwork);
  auto queued_announce = ticket;
  session.revoke();
  auto next_ticket = session.begin(physical_screen_mode_e::off);
  EXPECT_FALSE(queued_announce->load());
  EXPECT_TRUE(next_ticket->load());
}

TEST(DisplayRecovery, VirtualTargetWaitsUntilItsNewDisplayAppears) {
  const std::vector<std::string> absent { "physical" };
  EXPECT_FALSE(streaming::select_recovery_display(absent, "", "physical", true));
  EXPECT_FALSE(streaming::select_recovery_display(absent, "old-virtual", "physical", true));
  const std::vector<std::string> restored { "physical", "new-virtual" };
  EXPECT_EQ(streaming::select_recovery_display(restored, "new-virtual", "physical", true), "new-virtual");
}

TEST(DisplayRecovery, PhysicalFallbackAndManualSwitchRemainAvailable) {
  const std::vector<std::string> displays { "physical", "other" };
  EXPECT_EQ(streaming::select_recovery_display(displays, "missing", "physical", false), "physical");
  EXPECT_EQ(streaming::select_recovery_display(displays, "other", "physical", false), "other");
}

TEST(DisplayRecovery, PrivacyPinConsumesPhysicalSwitchWithoutChangingTheTarget) {
  int index = 1;
  EXPECT_FALSE(streaming::apply_display_switch(0, 2, true, index));
  EXPECT_EQ(index, 1);
  EXPECT_TRUE(streaming::apply_display_switch(0, 2, false, index));
  EXPECT_EQ(index, 0);
}

TEST(DisplayRecovery, FailedOrSkippedConfigurationDoesNotCommit) {
  int width = 100;
  EXPECT_FALSE(streaming::commit_display_resolution(true, false, [&] { width = 200; }));
  EXPECT_FALSE(streaming::commit_display_resolution(false, true, [&] { width = 200; }));
  EXPECT_EQ(width, 100);
  EXPECT_TRUE(streaming::commit_display_resolution(true, true, [&] { width = 200; }));
  EXPECT_EQ(width, 200);
}

TEST(DisplayRecovery, StoppedSessionsAreJoinedWhileActiveSessionsKeepWaiting) {
  struct session_t {
    bool stopped;
    int *joins;
  };
  int joins_a = 0;
  int joins_b = 0;
  std::vector<std::unique_ptr<session_t>> sessions;
  sessions.push_back(std::make_unique<session_t>(true, &joins_a));
  sessions.push_back(std::make_unique<session_t>(false, &joins_b));
  auto prune = [&] {
    return streaming::retain_active_recovery_sessions(sessions, [](const auto &session) { return session.stopped; }, [](auto &session) { ++*session.joins; });
  };
  EXPECT_TRUE(prune());
  ASSERT_EQ(sessions.size(), 1u);
  EXPECT_EQ(joins_a, 1);
  EXPECT_EQ(joins_b, 0);
  sessions.front()->stopped = true;
  EXPECT_FALSE(prune());
  EXPECT_TRUE(sessions.empty());
  EXPECT_EQ(joins_a, 1);
  EXPECT_EQ(joins_b, 1);
}

TEST(DisplayRecovery, NewSessionInheritsOnlyFromActiveSession) {
  struct session_t {
    bool stopped;
    std::string target;
  };
  std::vector<std::unique_ptr<session_t>> sessions;
  sessions.push_back(std::make_unique<session_t>(true, "vdd"));
  auto choose = [&] {
    return streaming::recovery_session_target(sessions, "physical", [](const auto &session) { return session.stopped; }, [](const auto &session) { return session.target; });
  };
  EXPECT_EQ(choose(), "physical");
  sessions.push_back(std::make_unique<session_t>(false, "active"));
  EXPECT_EQ(choose(), "active");
  sessions.clear();
  EXPECT_EQ(choose(), "physical");
}

TEST(DisplayRecovery, TrayTimeoutCannotCloseAReusedOrRebuiltVdd) {
  display_device::manual_vdd_owner_t owner;
  const auto initial = owner.created();
  using result = display_device::vdd_close_e;
  EXPECT_EQ(owner.close_blocker(initial, false, true, true), result::retry);
  EXPECT_FALSE(owner.close_blocker(initial, false, false, true));
  EXPECT_EQ(owner.close_blocker(initial, false, true, false), result::rejected);
  owner.invalidate();
  EXPECT_EQ(owner.close_blocker(initial, false, true, true), result::rejected);
  const auto next = owner.created();
  EXPECT_EQ(owner.close_blocker(initial, false, false, true), result::rejected);
  EXPECT_EQ(owner.close_blocker(next, true, true, true), result::rejected);
  EXPECT_EQ(owner.close_blocker(0, false, false, true), result::rejected);
  EXPECT_EQ(owner.close_blocker(std::nullopt, false, true, true), result::rejected);
  EXPECT_FALSE(owner.close_blocker(std::nullopt, false, false, true));
}

TEST(DisplayRecovery, FailedEnumerationNeitherConfirmsRemovalNorCreatesAHeadlessDisplay) {
  using action = display_device::vdd_recovery_e;
  struct device { std::string friendly_name; };
  using devices_t = std::map<std::string, device>;
  std::optional<devices_t> devices;
  auto recover = [&](bool keep, bool headless, bool cold_start) {
    return display_device::vdd_recovery(devices, "Zako", keep, headless, cold_start);
  };
  EXPECT_EQ(recover(false, false, false), action::retry);
  EXPECT_EQ(recover(true, true, true), action::retry);
  devices.emplace();
  EXPECT_EQ(recover(false, true, true), action::create);
  EXPECT_EQ(recover(false, true, false), action::keep);
  devices->emplace("id", device { "Zako" });
  EXPECT_EQ(recover(false, true, false), action::keep);
  EXPECT_EQ(recover(false, false, false), action::remove);
  devices->emplace("panel", device { "panel" });
  EXPECT_EQ(recover(false, true, false), action::remove);
  EXPECT_EQ(recover(true, false, false), action::keep);
}

TEST(DisplayRecovery, RemoteCloseRequiresAnUnambiguousNonVirtualCapture) {
  struct device { std::string display_name, friendly_name; };
  using devices_t = std::map<std::string, device>;
  std::optional<devices_t> devices;
  auto allowed = [&](const std::string &active) {
    return display_device::captures_other_display(devices, active, "Zako");
  };
  EXPECT_FALSE(allowed("panel"));
  devices = devices_t { { "id1", { "DISPLAY1", "panel" } }, { "id2", { "DISPLAY2", "Zako" } } };
  EXPECT_TRUE(allowed("id1"));
  EXPECT_TRUE(allowed("DISPLAY1"));
  EXPECT_TRUE(allowed("panel"));
  EXPECT_FALSE(allowed(""));
  EXPECT_FALSE(allowed("missing"));
  EXPECT_FALSE(allowed("id2"));
  EXPECT_FALSE(allowed("DISPLAY2"));
  EXPECT_FALSE(allowed("Zako"));
  devices->emplace("id3", device { "DISPLAY3", "panel" });
  EXPECT_FALSE(allowed("panel"));
}

TEST(DisplayRecovery, PendingRecoveryCanOnlyReuseTheVerifiedSoleVirtualDisplay) {
  struct device { std::string friendly_name; };
  using devices_t = std::map<std::string, device>;
  using layout_t = std::vector<std::vector<std::string>>;
  std::optional<devices_t> devices;
  const layout_t active { { "vdd" } };
  EXPECT_FALSE(display_device::is_isolated_vdd(devices, active, "Zako"));
  devices = devices_t { { "vdd", { "Zako" } } };
  EXPECT_TRUE(display_device::is_isolated_vdd(devices, active, "Zako"));
  EXPECT_FALSE(display_device::is_isolated_vdd(devices, layout_t {}, "Zako"));
  EXPECT_FALSE(display_device::is_isolated_vdd(devices, layout_t { { "other" } }, "Zako"));
  devices->emplace("monitor", device { "physical" });
  EXPECT_FALSE(display_device::is_isolated_vdd(devices, active, "Zako"));
}
