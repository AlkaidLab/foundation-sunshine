#include "src/display_device/stream_rotation.h"

#include <gtest/gtest.h>

#ifdef _WIN32
  #include "src/platform/windows/display_device/rotation_mode.h"
#endif

namespace {
  struct display_t {
    std::string device_id = "desktop-vdd";
    mutable int current = 0;
    mutable int writes = 0;
    bool fail = false;

    int
    angle() const {
      return current;
    }

    bool
    apply(int angle) const {
      ++writes;
      if (fail) return false;
      current = angle;
      return true;
    }
  };

  class StreamRotation: public testing::Test {
  protected:
    display_device::stream_rotation_t rotations;
    display_t display;
    static std::shared_ptr<std::atomic_bool>
    session() {
      return std::make_shared<std::atomic_bool>(true);
    }
    std::shared_ptr<std::atomic_bool> phone = session();

    void
    restore() {
      rotations.restore_finished([this](const auto &) { return &display; });
    }
  };

  TEST_F(StreamRotation, PhoneLeavesWhileDesktopOrPausedAppKeepsTheDisplay) {
    ASSERT_TRUE(rotations.rotate(phone, display, 90));
    restore();
    EXPECT_EQ(display.current, 90);
    phone->store(false);
    restore();
    EXPECT_EQ(display.current, 0);
    EXPECT_FALSE(rotations.rotate(phone, display, 90));
    restore();
    EXPECT_EQ(display.writes, 2);
  }

  TEST_F(StreamRotation, RepeatedRotationsPreserveAnOriginallyPortraitHost) {
    display.current = 270;
    ASSERT_TRUE(rotations.rotate(phone, display, 0));
    ASSERT_TRUE(rotations.rotate(phone, display, 180));
    phone->store(false);
    restore();
    EXPECT_EQ(display.current, 270);
  }

  TEST_F(StreamRotation, ReturningToOriginalCancelsCleanup) {
    ASSERT_TRUE(rotations.rotate(phone, display, 90));
    ASSERT_TRUE(rotations.rotate(phone, display, 0));
    phone->store(false);
    restore();
    EXPECT_EQ(display.writes, 2);
  }

  TEST_F(StreamRotation, ReplacementStreamOwnsTheSameRequestedAngle) {
    auto next = session();
    ASSERT_TRUE(rotations.rotate(phone, display, 90));
    ASSERT_TRUE(rotations.rotate(next, display, 90));
    phone->store(false);
    restore();
    EXPECT_EQ(display.current, 90);
    EXPECT_EQ(display.writes, 1);
    next->store(false);
    restore();
    EXPECT_EQ(display.current, 0);
  }

  TEST_F(StreamRotation, FailedChangeDoesNotStealOwnershipAndCleanupCanRetry) {
    ASSERT_TRUE(rotations.rotate(phone, display, 90));
    display.fail = true;
    EXPECT_FALSE(rotations.rotate(session(), display, 180));
    phone->store(false);
    restore();
    EXPECT_EQ(display.current, 90);
    display.fail = false;
    restore();
    EXPECT_EQ(display.current, 0);
  }

  TEST_F(StreamRotation, RecycledWindowsSourceNameCannotRotateADifferentVdd) {
    ASSERT_TRUE(rotations.rotate(phone, display, 90));
    phone->store(false);
    display.device_id = "phone-vdd";
    restore();
    EXPECT_EQ(display.writes, 1);
    display.device_id = "desktop-vdd";
    restore();
    EXPECT_EQ(display.current, 0);
  }

  TEST_F(StreamRotation, LeavesManualHostChangesAlone) {
    ASSERT_TRUE(rotations.rotate(phone, display, 90));
    display.current = 180;
    phone->store(false);
    restore();
    EXPECT_EQ(display.current, 180);
    EXPECT_EQ(display.writes, 1);
  }

  TEST_F(StreamRotation, ShutdownRestoresBeforeRtspJoinAndRejectsLateRequests) {
    ASSERT_TRUE(rotations.rotate(phone, display, 90));
    rotations.shutdown();
    restore();
    EXPECT_EQ(display.current, 0);
    EXPECT_FALSE(rotations.rotate(phone, display, 90));
  }

  TEST_F(StreamRotation, HotSwitchAndRollbackUseOriginalOrientation) {
    auto lookup = [&](const auto &) { return &display; };
    ASSERT_TRUE(rotations.rotate(phone, display, 90));
    ASSERT_TRUE(rotations.suspend(lookup));
    EXPECT_TRUE(rotations.swaps_axes(display.device_id, phone));
    EXPECT_FALSE(rotations.swaps_axes(display.device_id, session()));
    EXPECT_FALSE(rotations.swaps_axes("other", phone));
    EXPECT_EQ(display.current, 0);
    ASSERT_TRUE(rotations.resume(lookup));
    EXPECT_EQ(display.current, 90);
    phone->store(false);
    restore();
    EXPECT_EQ(display.current, 0);
  }

  TEST_F(StreamRotation, DisconnectDuringReconfigurationDoesNotReapply) {
    auto lookup = [&](const auto &) { return &display; };
    display.current = 270;
    ASSERT_TRUE(rotations.rotate(phone, display, 90));
    ASSERT_TRUE(rotations.suspend(lookup));
    EXPECT_FALSE(rotations.swaps_axes(display.device_id, phone));
    phone->store(false);
    ASSERT_TRUE(rotations.resume(lookup));
    EXPECT_EQ(display.current, 270);
    EXPECT_EQ(display.writes, 2);
  }

  TEST_F(StreamRotation, UnreadableDesktopBlocksPersistenceAndRetriesAfterUnlock) {
    auto locked = [](const auto &) -> display_t * { return nullptr; };
    ASSERT_TRUE(rotations.rotate(phone, display, 90));
    EXPECT_FALSE(rotations.suspend(locked));
    phone->store(false);
    EXPECT_FALSE(rotations.restore_finished(locked));
    EXPECT_TRUE(rotations.resume([&](const auto &) { return &display; }));
    EXPECT_EQ(display.current, 0);
  }

  TEST_F(StreamRotation, DestroyedVddNeedsNoModeChange) {
    ASSERT_TRUE(rotations.rotate(phone, display, 90));
    phone->store(false);
    rotations.forget(display.device_id);
    restore();
    EXPECT_EQ(display.writes, 1);
  }

  TEST_F(StreamRotation, ModeRebuildTransfersOnlyTheRequestingStreamsRotation) {
    auto lookup = [&](const auto &) { return &display; };
    ASSERT_TRUE(rotations.rotate(phone, display, 90));
    ASSERT_TRUE(rotations.suspend(lookup));
    rotations.replace_vdd(display.device_id, "replacement", phone);
    display.device_id = "replacement";
    ASSERT_TRUE(rotations.resume(lookup));
    EXPECT_EQ(display.current, 90);
    ASSERT_TRUE(rotations.suspend(lookup));
    rotations.replace_vdd(display.device_id, "other-client", session());
    display.device_id = "other-client";
    ASSERT_TRUE(rotations.resume(lookup));
    EXPECT_EQ(display.current, 0);
  }

  TEST_F(StreamRotation, LayoutRollbackDoesNotSaveAnotherLiveStreamsRotation) {
    auto lookup = [&](const auto &) { return &display; };
    ASSERT_TRUE(rotations.rotate(phone, display, 90));
    int saved = -1;
    ASSERT_TRUE(rotations.revert_layout(lookup, [&](bool allow_modes) {
      EXPECT_TRUE(allow_modes);
      saved = display.current;
      return true;
    }));
    EXPECT_EQ(saved, 0);
    ASSERT_TRUE(rotations.resume(lookup));
    EXPECT_EQ(display.current, 90);
  }

  TEST_F(StreamRotation, FailedRotationDoesNotBlockPrivacyLayoutRestore) {
    auto lookup = [&](const auto &) { return &display; };
    ASSERT_TRUE(rotations.rotate(phone, display, 90));
    phone->store(false);
    display.fail = true;
    ASSERT_TRUE(rotations.revert_layout(lookup, [&](bool allow_modes) {
      EXPECT_FALSE(allow_modes);
      display.fail = false;
      return true;
    }));
    restore();
    EXPECT_EQ(display.current, 0);
  }

  TEST_F(StreamRotation, DetachedDisplayDoesNotBlockANewStream) {
    ASSERT_TRUE(rotations.rotate(phone, display, 90));
    phone->store(false);
    display.device_id.clear();
    ASSERT_TRUE(rotations.suspend([&](const auto &) { return &display; }));
    EXPECT_EQ(display.writes, 1);
  }

  TEST_F(StreamRotation, FailedResumeIsRetriedUnlessHostHasIntervened) {
    auto lookup = [&](const auto &) { return &display; };
    ASSERT_TRUE(rotations.rotate(phone, display, 90));
    ASSERT_TRUE(rotations.suspend(lookup));
    display.fail = true;
    EXPECT_FALSE(rotations.resume(lookup));
    display.fail = false;
    display.current = 180;
    EXPECT_TRUE(rotations.resume(lookup));
    EXPECT_EQ(display.current, 180);
  }

#ifdef _WIN32
  TEST_F(StreamRotation, EmptyActivePathsOnlyAllowRebuildOnAnUnlockedDesktop) {
    using display_device::w_utils::rotation_target_departed;
    ASSERT_TRUE(rotations.rotate(phone, display, 90));
    phone->store(false);
    display.device_id.clear();
    auto query = [&](bool complete, std::optional<bool> locked) {
      return rotations.suspend([&](const auto &) {
        return rotation_target_departed(complete, locked) ? &display : nullptr;
      });
    };
    EXPECT_FALSE(query(false, false));
    EXPECT_FALSE(query(true, true));
    EXPECT_FALSE(query(true, std::nullopt));
    EXPECT_TRUE(query(true, false));
    EXPECT_TRUE(query(false, false));  // No stale record on the next launch.
    EXPECT_EQ(display.writes, 1);
  }

  TEST(WindowsRotation, TestsThenAppliesWithoutPersistingAndSwapsOnlyAcrossAxes) {
    DEVMODEW mode {};
    mode.dmDriverExtra = 42;
    mode.dmPelsWidth = 3840;
    mode.dmPelsHeight = 2160;
    for (const int angle : { 90, 270, 180, 0 }) {
      int calls = 0;
      auto change = [&](LPCWSTR, DEVMODEW *next, HWND, DWORD flags, LPVOID) {
        EXPECT_EQ(flags, calls++ == 0 ? CDS_TEST : 0u);
        EXPECT_EQ(next->dmDriverExtra, 0);
        EXPECT_EQ(next->dmFields, static_cast<DWORD>(DM_DISPLAYORIENTATION | DM_PELSWIDTH | DM_PELSHEIGHT));
        EXPECT_EQ(next->dmDisplayOrientation, static_cast<DWORD>(angle / 90));
        EXPECT_EQ(next->dmPelsWidth, angle % 180 ? 2160u : 3840u);
        EXPECT_EQ(next->dmPelsHeight, angle % 180 ? 3840u : 2160u);
        if (!flags) mode = *next;
        return DISP_CHANGE_SUCCESSFUL;
      };
      EXPECT_EQ(display_device::w_utils::apply_temporary_rotation(L"screen", mode, angle, change), DISP_CHANGE_SUCCESSFUL);
      EXPECT_EQ(calls, 2);
    }
  }

  TEST(WindowsRotation, RejectedModeIsNeverApplied) {
    int calls = 0;
    auto reject = [&](LPCWSTR, DEVMODEW *, HWND, DWORD flags, LPVOID) {
      ++calls;
      EXPECT_EQ(flags, static_cast<DWORD>(CDS_TEST));
      return DISP_CHANGE_BADMODE;
    };
    EXPECT_EQ(display_device::w_utils::apply_temporary_rotation(L"screen", {}, 90, reject), DISP_CHANGE_BADMODE);
    EXPECT_EQ(calls, 1);
  }
#endif
}  // namespace
