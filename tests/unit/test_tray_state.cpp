/**
 * @file tests/unit/test_tray_state.cpp
 * @brief Tests for the tray state published to the GUI user-session agent.
 */
#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <stdexcept>

#include <src/tray/tray_state.h>

#ifdef _WIN32
  #include <Windows.h>
  #include <src/touch_keyboard_session.h>
#endif

class TrayStateTest: public ::testing::Test {
protected:
  void
  SetUp() override {
    tray_state::set_change_sink({});
    tray_state::restore_after_cancel([] {});
    tray_state::clear_sessions();
    tray_state::set_touch_keyboard(std::nullopt);
    tray_state::clear_pairing_required();
    tray_state::clear_notification();
    tray_state::set_vdd_state(false, false, false, false);
    tray_state::set_vdd_confirmation(false);
    const auto operation_id = tray_state::begin_operation("test_reset");
    tray_state::complete_operation(operation_id, true);
    tray_state::set_idle();
  }

  void
  TearDown() override {
    tray_state::set_change_sink({});
  }
};

TEST_F(TrayStateTest, PublishesAndClearsTouchKeyboardPreference) {
  const auto before = tray_state::get().revision;
  tray_state::set_touch_keyboard(tray_state::touch_keyboard_t { false, 42 });
  const auto disabled = tray_state::to_json();
  EXPECT_FALSE(disabled.at("touch_keyboard").at("enabled").get<bool>());
  EXPECT_EQ(disabled.at("touch_keyboard").at("session_id"), 42);
  const auto revision = tray_state::get().revision;
  EXPECT_GT(revision, before);

  tray_state::set_touch_keyboard(tray_state::touch_keyboard_t { false, 42 });
  EXPECT_EQ(tray_state::get().revision, revision);
  tray_state::set_touch_keyboard(std::nullopt);
  EXPECT_TRUE(tray_state::to_json().at("touch_keyboard").is_null());
}

#ifdef _WIN32
TEST_F(TrayStateTest, TouchKeyboardPreferenceFollowsOwningSessions) {
  DWORD capture_session = 0;
  ASSERT_TRUE(ProcessIdToSessionId(GetCurrentProcessId(), &capture_session));
  EXPECT_FALSE(touch_kb::acquire(-1));
  EXPECT_TRUE(tray_state::to_json().at("touch_keyboard").is_null());

  auto first = touch_kb::acquire(0);
  ASSERT_TRUE(first);
  EXPECT_FALSE(tray_state::to_json().at("touch_keyboard").at("enabled").get<bool>());
  EXPECT_EQ(tray_state::to_json().at("touch_keyboard").at("session_id"), capture_session);

  auto second = touch_kb::acquire(1);
  ASSERT_TRUE(second);
  EXPECT_FALSE(tray_state::to_json().at("touch_keyboard").at("enabled").get<bool>());
  first.reset();
  EXPECT_TRUE(tray_state::to_json().at("touch_keyboard").at("enabled").get<bool>());
  second.reset();
  EXPECT_TRUE(tray_state::to_json().at("touch_keyboard").is_null());

  first = touch_kb::acquire(0);
  second = touch_kb::acquire(1);
  ASSERT_TRUE(first);
  ASSERT_TRUE(second);
  const auto revision = tray_state::get().revision;
  second.reset();
  EXPECT_FALSE(tray_state::to_json().at("touch_keyboard").at("enabled").get<bool>());
  EXPECT_EQ(tray_state::get().revision, revision);
  first.reset();
  EXPECT_TRUE(tray_state::to_json().at("touch_keyboard").is_null());
}
#endif

TEST_F(TrayStateTest, PublishesStreamingLifecycle) {
  const auto initial_revision = tray_state::get().revision;

  tray_state::set_streaming("Desktop");
  auto state = tray_state::get();
  EXPECT_EQ(state.status, tray_state::status_e::streaming);
  EXPECT_EQ(state.icon, "playing");
  EXPECT_EQ(state.tooltip, "Streaming Desktop");
  EXPECT_EQ(tray_state::to_json().at("can_end_stream"), true);
  EXPECT_EQ(state.app_name, "Desktop");
  EXPECT_GT(state.revision, initial_revision);
  EXPECT_GT(state.updated_at_ms, 0);

  tray_state::set_paused("Desktop");
  state = tray_state::get();
  EXPECT_EQ(state.status, tray_state::status_e::paused);
  EXPECT_EQ(state.icon, "pausing");
  EXPECT_EQ(state.tooltip, "Stream paused: Desktop");
  EXPECT_EQ(tray_state::to_json().at("can_end_stream"), true);

  tray_state::set_idle("Desktop", true);
  tray_state::restore_after_cancel([] {});
  EXPECT_EQ(tray_state::to_json().at("can_end_stream"), true);

  tray_state::set_idle("Desktop");
  EXPECT_EQ(tray_state::to_json().at("can_end_stream"), false);
  state = tray_state::get();
  EXPECT_EQ(state.status, tray_state::status_e::idle);
  EXPECT_EQ(state.icon, "default");
  EXPECT_EQ(state.tooltip, "Sunshine");
  EXPECT_EQ(state.app_name, "Desktop");
}

TEST_F(TrayStateTest, EndStreamRestoresPausedLayoutAfterAppExitOrClearApp) {
  tray_state::set_paused("Desktop");
  // Both normal process exit and clear_app reach proc_t::terminate().
  tray_state::set_idle("Desktop");
  const auto idle = tray_state::get();
  ASSERT_EQ(idle.status, tray_state::status_e::idle);
  ASSERT_FALSE(idle.retained_app);
  ASSERT_TRUE(tray_state::to_json().at("can_end_stream").get<bool>());

  int requests = 0;
  tray_state::restore_after_cancel([&] { ++requests; });
  EXPECT_EQ(requests, 1);
  EXPECT_GT(tray_state::get().revision, idle.revision);
  EXPECT_FALSE(tray_state::to_json().at("can_end_stream").get<bool>());
}

TEST_F(TrayStateTest, FailedDisplayRestoreLeavesEndStreamAvailable) {
  tray_state::set_paused("Desktop");
  tray_state::set_idle("Desktop");
  EXPECT_THROW(tray_state::restore_after_cancel([] { throw std::runtime_error("restore failed"); }), std::runtime_error);
  EXPECT_TRUE(tray_state::get().can_end_stream());
}

TEST_F(TrayStateTest, OldRestoreCannotConsumeANewerPausedLayout) {
  tray_state::set_paused("Desktop");
  tray_state::set_idle("Desktop");
  tray_state::restore_after_cancel([] {
    tray_state::set_streaming("Desktop");
    EXPECT_FALSE(tray_state::get().paused_layout.has_value());
    tray_state::set_paused("Desktop");
    tray_state::set_idle("Desktop");
  });
  EXPECT_TRUE(tray_state::get().can_end_stream());
}

TEST_F(TrayStateTest, SerializesPairingAndVddState) {
  tray_state::set_vdd_state(true, true, false, true);
  tray_state::set_vdd_confirmation(true, 42);
  tray_state::set_pairing_required("Moonlight Client");

  const auto json = tray_state::to_json();
  EXPECT_EQ(json.at("status"), "pairing");
  EXPECT_EQ(json.at("icon"), "locked");
  EXPECT_EQ(json.at("pairing_client_name"), "Moonlight Client");
  EXPECT_TRUE(json.at("notification").at("active"));
  EXPECT_GT(json.at("notification").at("id").get<std::uint64_t>(), 0);
  EXPECT_EQ(json.at("notification").at("action"), "open_pin");
  EXPECT_TRUE(json.at("vdd").at("active"));
  EXPECT_TRUE(json.at("vdd").at("keep_enabled"));
  EXPECT_FALSE(json.at("vdd").at("headless_create_enabled"));
  EXPECT_TRUE(json.at("vdd").at("cooldown"));
  EXPECT_TRUE(json.at("vdd").at("awaiting_confirmation"));
  EXPECT_EQ(json.at("vdd").at("confirmation_operation_id"), 42);

  tray_state::set_vdd_confirmation(false);
  const auto cleared_vdd = tray_state::to_json().at("vdd");
  EXPECT_FALSE(cleared_vdd.at("awaiting_confirmation"));
  EXPECT_EQ(cleared_vdd.at("confirmation_operation_id"), 0);

  tray_state::clear_pairing_required();
  const auto restored = tray_state::to_json();
  EXPECT_EQ(restored.at("status"), "idle");
  EXPECT_EQ(restored.at("icon"), "default");
  EXPECT_FALSE(restored.at("notification").at("active"));
}

TEST_F(TrayStateTest, PublishesActiveClientSessionSnapshots) {
  tray_state::add_session(12, "Living Room TV");
  tray_state::add_session(7, "Handheld", true);

  auto sessions = tray_state::to_json().at("sessions");
  ASSERT_EQ(sessions.size(), 2);
  EXPECT_EQ(sessions.at(0).at("id"), 7);
  EXPECT_EQ(sessions.at(0).at("client_name"), "Handheld");
  EXPECT_TRUE(sessions.at(0).at("highly_suspected_unknown_client"));
  EXPECT_EQ(sessions.at(1).at("id"), 12);
  EXPECT_EQ(sessions.at(1).at("client_name"), "Living Room TV");
  EXPECT_FALSE(sessions.at(1).at("highly_suspected_unknown_client"));

  tray_state::add_session(12, "Living Room Moonlight");
  sessions = tray_state::to_json().at("sessions");
  ASSERT_EQ(sessions.size(), 2);
  EXPECT_EQ(sessions.at(1).at("client_name"), "Living Room Moonlight");

  tray_state::remove_session(7);
  sessions = tray_state::to_json().at("sessions");
  ASSERT_EQ(sessions.size(), 1);
  EXPECT_EQ(sessions.at(0).at("id"), 12);
}

TEST_F(TrayStateTest, PairingClearsPreviousNotificationContent) {
  tray_state::set_notification("Audio warning", "Audio device unavailable", "default");
  tray_state::set_pairing_required("Moonlight Client");

  const auto notification = tray_state::to_json().at("notification");
  EXPECT_TRUE(notification.at("title").get<std::string>().empty());
  EXPECT_TRUE(notification.at("message").get<std::string>().empty());
  EXPECT_EQ(notification.at("action"), "open_pin");
}

TEST_F(TrayStateTest, PairingDoesNotDestroyStreamingState) {
  tray_state::set_streaming("Desktop");
  tray_state::set_pairing_required("Moonlight Client");

  auto json = tray_state::to_json();
  EXPECT_EQ(json.at("status"), "pairing");
  EXPECT_EQ(json.at("icon"), "locked");

  tray_state::set_paused("Desktop");
  json = tray_state::to_json();
  EXPECT_EQ(json.at("status"), "pairing");

  tray_state::clear_pairing_required();
  json = tray_state::to_json();
  EXPECT_EQ(json.at("status"), "paused");
  EXPECT_EQ(json.at("icon"), "pausing");
  EXPECT_EQ(json.at("tooltip"), "Stream paused: Desktop");
}

TEST_F(TrayStateTest, NotificationDoesNotDestroyStreamingState) {
  tray_state::set_streaming("Desktop");
  tray_state::set_notification("Audio warning", "Audio device unavailable", "default");

  auto json = tray_state::to_json();
  EXPECT_EQ(json.at("status"), "notification");
  EXPECT_EQ(json.at("tooltip"), "Audio warning");

  tray_state::clear_notification();
  json = tray_state::to_json();
  EXPECT_EQ(json.at("status"), "streaming");
  EXPECT_EQ(json.at("icon"), "playing");
  EXPECT_EQ(json.at("tooltip"), "Streaming Desktop");
}

TEST_F(TrayStateTest, StreamNoticeWaitsForVideoAndNeverReplacesPendingNotifications) {
  auto notify = [] { return tray_state::set_notification("Privacy", "Virtual touch allowed", "default", {}, tray_state::notification_policy_e::when_streaming_and_free); };
  EXPECT_EQ(notify(), 0u);
  tray_state::set_streaming("Desktop");
  tray_state::set_pairing_required("Phone");
  EXPECT_EQ(notify(), 0u);
  EXPECT_EQ(tray_state::get().notification.action, "open_pin");
  tray_state::clear_pairing_required();
  const auto id = notify();
  ASSERT_NE(id, 0u);
  EXPECT_EQ(notify(), 0u);
  EXPECT_EQ(tray_state::get().notification.id, id);
}

TEST_F(TrayStateTest, OldNotificationTimerCannotClearNewNotification) {
  const auto old_id = tray_state::set_notification("Old", "Old notification");
  const auto new_id = tray_state::set_notification("New", "New notification");

  tray_state::clear_notification_if(old_id);
  auto json = tray_state::to_json();
  EXPECT_EQ(json.at("status"), "notification");
  EXPECT_EQ(json.at("tooltip"), "New");

  tray_state::clear_notification_if(new_id);
  json = tray_state::to_json();
  EXPECT_NE(json.at("status"), "notification");
}

TEST_F(TrayStateTest, PublishesStableProtocolIdentity) {
  const auto first = tray_state::to_json();
  const auto second = tray_state::to_json();

  EXPECT_EQ(first.at("protocol_version"), tray_state::protocol_version);
  EXPECT_FALSE(first.at("instance_id").get<std::string>().empty());
  EXPECT_EQ(first.at("instance_id"), second.at("instance_id"));
  EXPECT_TRUE(first.at("owner") == "gui" || first.at("owner") == "core" || first.at("owner") == "disabled");
  EXPECT_TRUE(first.at("capabilities").is_array());
  EXPECT_NE(
    std::find(first.at("capabilities").begin(), first.at("capabilities").end(), "events-v1"),
    first.at("capabilities").end());
  EXPECT_NE(
    std::find(first.at("capabilities").begin(), first.at("capabilities").end(), "sessions-v1"),
    first.at("capabilities").end());
  EXPECT_NE(
    std::find(first.at("capabilities").begin(), first.at("capabilities").end(), "shutdown"),
    first.at("capabilities").end());
}

TEST_F(TrayStateTest, PublishesChangesToTheEventSink) {
  std::atomic<int> changes { 0 };
  tray_state::set_change_sink([&changes]() {
    ++changes;
  });

  tray_state::set_idle();
  const auto notification_id = tray_state::set_notification("Notice", "Changed");
  tray_state::clear_notification_if(notification_id + 1);
  EXPECT_EQ(changes.load(), 2);

  tray_state::clear_notification_if(notification_id);
  EXPECT_EQ(changes.load(), 3);
}

TEST_F(TrayStateTest, PublishesAsynchronousOperationLifecycle) {
  const auto operation_id = tray_state::begin_operation("vdd_create");
  auto operation = tray_state::to_json().at("operation");
  EXPECT_EQ(operation.at("id"), operation_id);
  EXPECT_EQ(operation.at("action"), "vdd_create");
  EXPECT_EQ(operation.at("state"), "running");

  tray_state::complete_operation(operation_id + 1, false, {}, "stale");
  EXPECT_EQ(tray_state::to_json().at("operation").at("state"), "running");

  tray_state::complete_operation(operation_id, false, {}, "create failed");
  operation = tray_state::to_json().at("operation");
  EXPECT_EQ(operation.at("state"), "failed");
  EXPECT_EQ(operation.at("error"), "create failed");
}

TEST_F(TrayStateTest, AcknowledgesOnlyCurrentNonPairingNotification) {
  const auto old_id = tray_state::set_notification("Old", "Old notification");
  const auto current_id = tray_state::set_notification("Current", "Current notification");

  EXPECT_FALSE(tray_state::acknowledge_notification(old_id));
  EXPECT_TRUE(tray_state::to_json().at("notification").at("active"));
  EXPECT_TRUE(tray_state::acknowledge_notification(current_id));
  EXPECT_FALSE(tray_state::to_json().at("notification").at("active"));

  tray_state::set_pairing_required("Moonlight Client");
  const auto pairing_id = tray_state::to_json().at("notification").at("id").get<std::uint64_t>();
  EXPECT_FALSE(tray_state::acknowledge_notification(pairing_id));
  EXPECT_TRUE(tray_state::to_json().at("notification").at("active"));
  tray_state::clear_pairing_required();
}

TEST_F(TrayStateTest, PublishesTheLaunchSplashAndOnlyWhenItChanges) {
  tray_state::launch_t launch;
  launch.id = "100-1";
  launch.active = true;
  launch.app_id = "13";
  launch.app_name = "Genshin Impact";
  launch.stage = "waiting-window";
  launch.display = "\\\\.\\DISPLAY3";
  launch.pids = { 4242, 4343 };
  launch.started_at_ms = 100;
  launch.deadline_ms = 60100;

  const auto before = tray_state::get().revision;
  tray_state::set_launch(launch);
  const auto after = tray_state::get().revision;
  EXPECT_GT(after, before);

  tray_state::set_launch(launch);  // the same state again: no revision, no event for the Panel
  EXPECT_EQ(tray_state::get().revision, after);

  const auto json = tray_state::to_json();
  const auto &published = json.at("launch");
  EXPECT_EQ(published.at("id"), "100-1");
  EXPECT_TRUE(published.at("active").get<bool>());
  EXPECT_EQ(published.at("app_name"), "Genshin Impact");
  EXPECT_EQ(published.at("stage"), "waiting-window");
  EXPECT_EQ(published.at("display"), "\\\\.\\DISPLAY3");
  EXPECT_EQ(published.at("pids"), nlohmann::json::array({ 4242, 4343 }));
  EXPECT_EQ(published.at("deadline_ms"), 60100);
  EXPECT_NE(std::find(json.at("capabilities").begin(), json.at("capabilities").end(), "launch-splash-v1"), json.at("capabilities").end());

  launch.active = false;
  tray_state::set_launch(launch);
  EXPECT_GT(tray_state::get().revision, after);
  EXPECT_FALSE(tray_state::to_json().at("launch").at("active").get<bool>());
}
