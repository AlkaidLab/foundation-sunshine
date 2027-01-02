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
    apply(bool restoring, ERole fail = ERole_enum_count) {
      return switch_capture_defaults(saved, mic, restoring, [&](ERole role) { return inputs.at(role); }, [&](ERole role, const std::wstring &id) {
        ++writes;
        if (role == fail) return false;
        inputs.at(role) = id;
        return true; });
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
    EXPECT_TRUE(session.preserved_roles(saved).empty());
    ASSERT_EQ(session.eligible->size(), 3U);
    saved[1].id = L"manual";
    auto preserved = session.preserved_roles(saved);
    ASSERT_EQ(preserved.size(), 1U);
    EXPECT_EQ(preserved.front().role, eConsole);
    EXPECT_EQ(preserved.front().id, L"manual");
    EXPECT_EQ(session.eligible->size(), 2U);
    saved[1].id = L"desk";
    EXPECT_EQ(session.preserved_roles(saved).size(), 1U);
    capture_selection_t next_session;
    EXPECT_TRUE(next_session.preserved_roles(saved).empty());
  }

  TEST_F(UsbMicDefaults, ManualReturnToOriginalInputSurvivesReconnect) {
    capture_selection_t session;
    EXPECT_TRUE(session.preserved_roles(saved).empty());
    auto active = saved;
    active[2].id = mic;
    active[3].id = mic;
    session.remember_overrides(active, mic);
    const auto preserved = session.preserved_roles(saved);
    ASSERT_EQ(preserved.size(), 1U);
    EXPECT_EQ(preserved.front().role, eConsole);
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
