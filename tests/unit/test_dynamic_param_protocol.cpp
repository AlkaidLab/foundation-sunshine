#include "src/streaming/control_sessions.h"
#include "src/streaming/dynamic_param_protocol.h"
#include "src/streaming/dynamic_param_session.h"

#include <array>
#include <future>
#include <gtest/gtest.h>
#include <memory>

TEST(DynamicParamProtocol, EncodesHostBitrateCallbackAsLittleEndianWords) {
  const auto payload = streaming::dynamic_param_protocol::encode_bitrate_update(400000);
  EXPECT_EQ(payload, (std::array<std::uint8_t, 8> { 2, 0, 0, 0, 0x80, 0x1A, 0x06, 0 }));

  std::int32_t bitrate = 0;
  EXPECT_TRUE(streaming::dynamic_param_protocol::decode_bitrate_update(
    std::string_view { reinterpret_cast<const char *>(payload.data()), payload.size() }, bitrate));
  EXPECT_EQ(bitrate, 400000);
}

TEST(DynamicParamProtocol, RejectsWrongTypeLengthAndRange) {
  std::int32_t bitrate = 0;
  const auto valid = streaming::dynamic_param_protocol::encode_bitrate_update(1000);
  std::string payload(reinterpret_cast<const char *>(valid.data()), valid.size());
  payload[0] = 3;
  EXPECT_FALSE(streaming::dynamic_param_protocol::decode_bitrate_update(payload, bitrate));
  payload = std::string(7, '\0');
  EXPECT_FALSE(streaming::dynamic_param_protocol::decode_bitrate_update(payload, bitrate));
  const auto invalid = streaming::dynamic_param_protocol::encode_bitrate_update(800001);
  EXPECT_FALSE(streaming::dynamic_param_protocol::decode_bitrate_update(
    std::string_view { reinterpret_cast<const char *>(invalid.data()), invalid.size() }, bitrate));
}

TEST(DynamicParamProtocol, BitrateCallbackUsesTheRegistryBitNotUpstreamResolution) {
  // 0x4000 is the next free fork bit after endpoint refresh (0x8000); 0x400 is
  // the upstream resolution-change request and is never used for bitrate here.
  EXPECT_EQ(streaming::dynamic_param_protocol::bitrate_callback_feature, 0x4000u);
  EXPECT_NE(streaming::dynamic_param_protocol::bitrate_callback_feature, 0x400u);
}

namespace {
  using streaming::dynamic_param_candidate_t;
  using streaming::dynamic_param_session_status_e;
  using streaming::select_dynamic_param_session;

  TEST(DynamicParamSession, SelectsTheOnlyOwnedSessionWithAnyName) {
    const std::array sessions {
      dynamic_param_candidate_t { "cert-a", "stream-name", true, false, true },
    };

    for (const auto name : { "unknown", "other-name", "" }) {
      const auto match = select_dynamic_param_session(sessions, "cert-a", name);
      EXPECT_EQ(match.status, dynamic_param_session_status_e::matched);
      EXPECT_EQ(match.index, 0u);
    }
  }

  TEST(DynamicParamSession, SelectsBetweenIdenticalNamesByCertificate) {
    const std::array sessions {
      dynamic_param_candidate_t { "cert-b", "same", true, false, true },
      dynamic_param_candidate_t { "cert-a", "same", true, false, true },
    };

    const auto match = select_dynamic_param_session(sessions, "cert-a", "same");
    EXPECT_EQ(match.status, dynamic_param_session_status_e::matched);
    EXPECT_EQ(match.index, 1u);
  }

  TEST(DynamicParamSession, Returns404WithoutAnOwnedSessionOrAnAuthenticatedClient) {
    const std::array sessions {
      dynamic_param_candidate_t { "cert-b", "other-client", true, false, true },
    };

    EXPECT_EQ(static_cast<int>(select_dynamic_param_session(sessions, "cert-a", "other-client").status), 404);
    EXPECT_EQ(static_cast<int>(select_dynamic_param_session(sessions, "", "other-client").status), 404);

    const std::array unowned {
      dynamic_param_candidate_t { "", "unowned", true, false, true },
    };
    EXPECT_EQ(static_cast<int>(select_dynamic_param_session(unowned, "", "unowned").status), 404);
  }

  TEST(DynamicParamSession, Returns409WhenOwnedSessionsCannotBeDisambiguated) {
    const std::array sessions {
      dynamic_param_candidate_t { "cert-a", "same", true, false, true },
      dynamic_param_candidate_t { "cert-a", "same", true, false, true },
      dynamic_param_candidate_t { "cert-a", "unknown", true, false, true },
      dynamic_param_candidate_t { "cert-b", "other-client", true, false, true },
    };

    for (const auto name : { "unknown", "same", "other-client", "" }) {
      EXPECT_EQ(static_cast<int>(select_dynamic_param_session(sessions, "cert-a", name).status), 409);
    }
  }

  TEST(DynamicParamSession, AcceptsAUniqueNameWithinTheAuthenticatedClientsSessions) {
    const std::array sessions {
      dynamic_param_candidate_t { "cert-b", "second", true, false, true },
      dynamic_param_candidate_t { "cert-a", "first", true, false, true },
      dynamic_param_candidate_t { "cert-a", "second", true, false, true },
    };

    const auto match = select_dynamic_param_session(sessions, "cert-a", "second");
    EXPECT_EQ(match.status, dynamic_param_session_status_e::matched);
    EXPECT_EQ(match.index, 2u);
  }

  TEST(DynamicParamSession, SkipsStoppedControlOnlyAndBudgetlessSessions) {
    const std::array sessions {
      dynamic_param_candidate_t { "cert-a", "stopped", false, false, true },
      dynamic_param_candidate_t { "cert-a", "control-only", true, true, true },
      dynamic_param_candidate_t { "cert-a", "budgetless", true, false, false },
      dynamic_param_candidate_t { "cert-a", "video", true, false, true },
    };

    const auto match = select_dynamic_param_session(sessions, "cert-a", "budgetless");
    EXPECT_EQ(match.status, dynamic_param_session_status_e::matched);
    EXPECT_EQ(match.index, 3u);
    EXPECT_EQ(static_cast<int>(select_dynamic_param_session(std::span { sessions }.first(3), "cert-a", "unknown").status), 404);
  }
}  // namespace

TEST(ControlSessions, ShutdownDetachesBeforeAReaderThatAlreadyRetainedTheBroadcast) {
  struct session_t {};
  auto session = std::make_shared<session_t>();
  const std::weak_ptr<session_t> lifetime = session;
  const auto broadcast = std::make_shared<streaming::control_sessions_t<session_t>>();
  ASSERT_TRUE(broadcast->add(*session));

  std::promise<void> retained;
  std::promise<void> resume;
  auto lookup = std::async(std::launch::async, [&] {
    const auto pending_request = broadcast;
    retained.set_value();
    resume.get_future().wait();
    const auto lock = pending_request->lock();
    return (*pending_request)->size();
  });

  retained.get_future().wait();
  const auto retiring = broadcast->close();
  EXPECT_EQ(retiring, (std::vector<session_t *> { session.get() }));

  // RTSP can now finish joining and destroy the session while the reader
  // retains the broadcaster. The reader checks membership without dereferencing a stale entry.
  session.reset();
  EXPECT_TRUE(lifetime.expired());
  resume.set_value();
  EXPECT_EQ(lookup.get(), 0u);

  session_t late_session;
  EXPECT_FALSE(broadcast->add(late_session));
}
