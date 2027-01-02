/**
 * @file tests/unit/test_stream_session_observability.cpp
 * @brief Tests for streaming-session lifecycle and telemetry.
 */

#include <atomic>
#include <thread>

#include <nlohmann/json.hpp>

#include "src/process.h"
#include "src/stream.h"
#include "src/nvhttp/sessions.h"

#include "../tests_common.h"

// These identifiers are consumed through session JSON, webhooks and logs.
// Their spelling is a compatibility contract, even when the mapping is simple.
TEST(StreamSessionObservability, NamesEveryStopReason) {
  using stream::session::stop_reason_e;
  using stream::session::stop_reason_name;

  EXPECT_STREQ(stop_reason_name(stop_reason_e::none), "none");
  EXPECT_STREQ(stop_reason_name(stop_reason_e::control_disconnect), "control_disconnect");
  EXPECT_STREQ(stop_reason_name(stop_reason_e::control_timeout), "control_timeout");
  EXPECT_STREQ(stop_reason_name(stop_reason_e::protocol_error), "protocol_error");
  EXPECT_STREQ(stop_reason_name(stop_reason_e::video_ended), "video_ended");
  EXPECT_STREQ(stop_reason_name(stop_reason_e::audio_ended), "audio_ended");
  EXPECT_STREQ(stop_reason_name(stop_reason_e::client_cancel), "client_cancel");
  EXPECT_STREQ(stop_reason_name(stop_reason_e::host_terminate), "host_terminate");
}

TEST(StreamSessionCancel, TrayPreservesStandaloneAppsAndNewLaunches) {
  using proc::launch_origin_e;
  EXPECT_FALSE(proc::can_terminate_from_tray(launch_origin_e::standalone, false));
  EXPECT_FALSE(proc::can_terminate_from_tray(launch_origin_e::standalone, true));
  EXPECT_FALSE(proc::can_terminate_from_tray(launch_origin_e::stream, true));
  EXPECT_TRUE(proc::can_terminate_from_tray(launch_origin_e::stream, false));
}

TEST(StreamSessionCancel, ManualStopOverridesAutoEndInEitherOrder) {
  using stream::session::cancel_e;
  using stream::session::merge_cancel;
  for (auto automatic : { cancel_e::auto_keep, cancel_e::auto_terminate }) {
    std::atomic<cancel_e> pending { cancel_e::idle };
    EXPECT_TRUE(merge_cancel(pending, automatic));
    EXPECT_FALSE(merge_cancel(pending, cancel_e::tray));
    EXPECT_EQ(pending.exchange(cancel_e::idle), cancel_e::tray);
    EXPECT_TRUE(merge_cancel(pending, cancel_e::tray));
    EXPECT_FALSE(merge_cancel(pending, automatic));
    EXPECT_EQ(pending.load(), cancel_e::tray);
    EXPECT_FALSE(merge_cancel(pending, cancel_e::client));
    EXPECT_EQ(pending.load(), cancel_e::client);
  }
}

TEST(StreamSessionCancel, ManualStopRacingWithSkippedAutoEndIsNeverLost) {
  using stream::session::cancel_e;
  using stream::session::merge_cancel;
  std::atomic<cancel_e> pending { cancel_e::auto_keep };
  bool posted = false;
  std::thread manual([&] { posted = merge_cancel(pending, cancel_e::tray); });
  const auto consumed = pending.exchange(cancel_e::idle);
  manual.join();
  // Either the skipped task consumes the manual request for retry, or
  // the manual caller owns a fresh task. Never both and never neither.
  EXPECT_EQ(consumed, posted ? cancel_e::auto_keep : cancel_e::tray);
  EXPECT_EQ(pending.load(), posted ? cancel_e::tray : cancel_e::idle);
}

TEST(StreamSessionObservability, PreservesFirstStopReason) {
  using stream::session::lifecycle_t;
  using stream::session::state_e;
  using stream::session::stop_reason_e;

  lifecycle_t lifecycle { state_e::RUNNING };

  EXPECT_TRUE(lifecycle.request_stop(stop_reason_e::control_disconnect));
  EXPECT_FALSE(lifecycle.request_stop(stop_reason_e::video_ended));

  const auto snapshot = lifecycle.snapshot();
  EXPECT_EQ(snapshot.state, state_e::STOPPING);
  EXPECT_EQ(snapshot.stop_reason, stop_reason_e::control_disconnect);
}

TEST(StreamSessionObservability, PublishesOneConcurrentStopReason) {
  using stream::session::lifecycle_t;
  using stream::session::state_e;
  using stream::session::stop_reason_e;

  lifecycle_t lifecycle { state_e::RUNNING };
  std::atomic<int> winners { 0 };
  std::thread control_stop([&]() {
    winners += lifecycle.request_stop(stop_reason_e::control_disconnect);
  });
  std::thread video_stop([&]() {
    winners += lifecycle.request_stop(stop_reason_e::video_ended);
  });

  control_stop.join();
  video_stop.join();

  const auto snapshot = lifecycle.snapshot();
  EXPECT_EQ(winners.load(), 1);
  EXPECT_EQ(snapshot.state, state_e::STOPPING);
  EXPECT_NE(snapshot.stop_reason, stop_reason_e::none);
}

TEST(StreamSessionObservability, SerializesSessionBoundaries) {
  stream::session::lifecycle_t lifecycle { stream::session::state_e::RUNNING };
  ASSERT_TRUE(lifecycle.request_stop(stream::session::stop_reason_e::control_disconnect));
  stream::session_info_t info {};
  info.stop_reason = stream::session::stop_reason_name(lifecycle.snapshot().stop_reason);
  info.uptime_ms = 123;
  info.control_connected = false;
  info.control_idle_ms = -1;
  info.video_idle_ms = -1;
  info.audio_idle_ms = -1;

  const auto json = nvhttp::sessions::make_session_json(info);

  EXPECT_EQ(json["stop_reason"], "control_disconnect");
  EXPECT_EQ(json["uptime_ms"], 123);
  EXPECT_EQ(json["control_connected"], false);
  EXPECT_TRUE(json["control_idle_ms"].is_null());
  EXPECT_TRUE(json["video_idle_ms"].is_null());
  EXPECT_TRUE(json["audio_idle_ms"].is_null());
}

TEST(StreamSessionObservability, SerializesCodecAndReportedLoss) {
  stream::session_info_t info {};
  info.video_format = 1;
  info.codec = stream::codec_name(info.video_format);

  auto json = nvhttp::sessions::make_session_json(info);
  EXPECT_EQ(json["video_format"], 1);
  EXPECT_EQ(json["codec"], "hevc");
  EXPECT_TRUE(json["packet_loss"].is_null());
  EXPECT_TRUE(json["dropped_frames"].is_null());

  info.packet_loss = 2.5;
  info.dropped_frames = 3;
  json = nvhttp::sessions::make_session_json(info);
  EXPECT_DOUBLE_EQ(json["packet_loss"].get<double>(), 2.5);
  EXPECT_EQ(json["dropped_frames"], 3);
}
