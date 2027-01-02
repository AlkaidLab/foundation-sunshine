/**
 * @file tests/unit/platform/windows/test_usb_mic_defaults.cpp
 * @brief Capture role selection around the lifetime of the USB microphone.
 */
#ifdef _WIN32

  #include "src/platform/windows/audio_default_guard.h"

  #include <gtest/gtest.h>
  #include <map>

namespace {
  using namespace platf::audio;

  struct UsbMicDefaults: testing::Test {
    std::vector<default_endpoint> saved {
      { eRender, eConsole, L"speakers" },
      { eCapture, eConsole, L"desk" },
      { eCapture, eMultimedia, L"studio" },
      { eCapture, eCommunications, L"headset" },
    };
    std::map<ERole, std::wstring> inputs {
      { eConsole, L"desk" }, { eMultimedia, L"studio" }, { eCommunications, L"headset" }
    };
    std::wstring mic = L"usb";
    int writes = 0;

    bool
    apply(bool restoring, ERole fail = ERole_enum_count, std::set<ERole> *acquired = nullptr) {
      return switch_capture_defaults(saved, mic, restoring, [&](ERole role) { return inputs.at(role); }, [&](ERole role, const std::wstring &id) {
        ++writes;
        if (role == fail) return false;
        inputs.at(role) = id;
        return true; }, acquired);
    }
  };

  TEST_F(UsbMicDefaults, ReusedEndpointRequiresUsbIdentity) {
    const std::optional<std::set<std::wstring>> before { { mic } };
    EXPECT_FALSE(matches_session_mic(before, mic, false));
    EXPECT_TRUE(matches_session_mic(before, mic, true));
    EXPECT_TRUE(matches_session_mic(before, L"new", false));
  }

  TEST_F(UsbMicDefaults, MissingSnapshotOnlyRestoresVerifiedMicRoles) {
    EXPECT_FALSE(matches_session_mic(std::nullopt, mic, false));
    ASSERT_TRUE(matches_session_mic(std::nullopt, mic, true));
    inputs[eConsole] = mic;
    inputs[eCommunications] = L"manual";
    EXPECT_TRUE(apply(true));
    EXPECT_EQ(inputs[eConsole], L"desk");
    EXPECT_EQ(inputs[eCommunications], L"manual");
    EXPECT_EQ(writes, 1);
  }

  TEST_F(UsbMicDefaults, ReconnectPreservesOnlyTheRolesTheUserChanged) {
    capture_selection_t session;
    EXPECT_EQ(session.plan(saved).select.size(), 3U);
    saved[1].id = L"manual";
    const auto plan = session.plan(saved);
    ASSERT_EQ(plan.preserve.size(), 1U);
    EXPECT_EQ(plan.preserve.front().role, eConsole);
    EXPECT_EQ(plan.preserve.front().id, L"manual");
    EXPECT_EQ(plan.select.size(), 2U);
    saved[1].id = L"desk";
    EXPECT_EQ(session.plan(saved).preserve.size(), 1U);
    capture_selection_t next_session;
    EXPECT_TRUE(next_session.plan(saved).preserve.empty());
  }

  TEST_F(UsbMicDefaults, ManualReturnToOriginalInputSurvivesReconnect) {
    capture_selection_t session;
    EXPECT_TRUE(session.plan(saved).preserve.empty());
    ASSERT_TRUE(apply(false, ERole_enum_count, &session.acquired));
    auto active = saved;
    active[2].id = mic;
    active[3].id = mic;
    session.observe_defaults(active, mic, [&] { return std::optional { std::set { mic } }; });
    // By stop time Windows has fallen back for every role and the USB ID is gone.
    session.observe_defaults(saved, mic, [] { return std::optional { std::set<std::wstring> {} }; });
    EXPECT_EQ(writes, 3);
    const auto preserved = session.plan(saved).preserve;
    ASSERT_EQ(preserved.size(), 1U);
    EXPECT_EQ(preserved.front().role, eConsole);
  }

  TEST_F(UsbMicDefaults, DisconnectFallbackDoesNotCountAsManualSelection) {
    capture_selection_t session;
    session.plan(saved);
    ASSERT_TRUE(apply(false, ERole_enum_count, &session.acquired));
    session.observe_defaults(saved, mic, [] { return std::optional<std::set<std::wstring>> {}; });
    session.observe_defaults(saved, mic, [] { return std::optional<std::set<std::wstring>> { { L"desk" } }; });
    EXPECT_EQ(session.plan(saved).select.size(), 3U);
  }

  TEST_F(UsbMicDefaults, FailedSwitchIsRetriedButManualChangeAfterPromotionIsKept) {
    capture_selection_t session;
    ASSERT_EQ(session.plan(saved).select.size(), 3U);
    inputs[eCommunications] = mic;  // Windows already promoted this role.
    EXPECT_FALSE(apply(false, eConsole, &session.acquired));
    EXPECT_FALSE(session.acquired.contains(eConsole));
    EXPECT_TRUE(session.acquired.contains(eMultimedia));
    EXPECT_TRUE(session.acquired.contains(eCommunications));
    auto active = saved;
    active[2].id = mic;
    session.observe_defaults(active, mic, [&] { return std::optional { std::set { mic } }; });
    const auto retry = session.plan(saved);
    ASSERT_EQ(retry.preserve.size(), 1U);
    EXPECT_EQ(retry.preserve.front().role, eCommunications);
    ASSERT_EQ(retry.select.size(), 2U);
    EXPECT_EQ(retry.select.front().role, eConsole);
  }

  TEST_F(UsbMicDefaults, MissingSnapshotsAndPartialReadsDoNotRevokeRoles) {
    capture_selection_t session;
    EXPECT_TRUE(session.plan(std::nullopt).select.empty());
    EXPECT_EQ(session.plan(saved).select.size(), 3U);
    EXPECT_TRUE(session.plan(std::nullopt).select.empty());
    auto partial = saved;
    partial.pop_back();
    EXPECT_EQ(session.plan(partial).select.size(), 2U);
    EXPECT_EQ(session.plan(saved).select.size(), 3U);
  }

  TEST_F(UsbMicDefaults, RestoresEachRoleAndIgnoresPlayback) {
    auto before = inputs;
    ASSERT_TRUE(apply(false));
    EXPECT_EQ(writes, 3);
    for (const auto &[role, id] : inputs) EXPECT_EQ(id, mic);
    ASSERT_TRUE(apply(true));
    EXPECT_EQ(inputs, before);
    EXPECT_EQ(writes, 6);
  }

  TEST_F(UsbMicDefaults, PreservesChangesDuringEnumerationAndStreaming) {
    inputs[eConsole] = L"manual";
    ASSERT_TRUE(apply(false));
    EXPECT_EQ(inputs[eConsole], L"manual");
    inputs[eCommunications] = L"other";
    ASSERT_TRUE(apply(true));
    EXPECT_EQ(inputs[eConsole], L"manual");
    EXPECT_EQ(inputs[eCommunications], L"other");
    EXPECT_EQ(inputs[eMultimedia], L"studio");
  }

  TEST_F(UsbMicDefaults, HandlesAutomaticPromotionAndPartialFailure) {
    inputs[eCommunications] = mic;
    EXPECT_FALSE(apply(false, eConsole));
    EXPECT_EQ(inputs[eConsole], L"desk");
    EXPECT_EQ(inputs[eMultimedia], mic);
    EXPECT_EQ(writes, 2);
    ASSERT_TRUE(apply(true));
    EXPECT_EQ(inputs[eCommunications], L"headset");
    EXPECT_EQ(inputs[eMultimedia], L"studio");
    EXPECT_EQ(writes, 4);
  }

  TEST_F(UsbMicDefaults, MissingCurrentRoleDoesNotBlockOtherRoles) {
    inputs[eMultimedia].clear();
    EXPECT_FALSE(apply(false));
    EXPECT_TRUE(inputs[eMultimedia].empty());
    EXPECT_EQ(writes, 2);
    EXPECT_FALSE(apply(true));
    EXPECT_EQ(inputs[eConsole], L"desk");
    EXPECT_EQ(inputs[eCommunications], L"headset");
  }

  TEST_F(UsbMicDefaults, RequiresBothSnapshotAndTarget) {
    mic.clear();
    EXPECT_FALSE(apply(false));
    mic = L"usb";
    saved.clear();
    apply(false);
    EXPECT_EQ(writes, 0);
  }
}  // namespace

#endif
