/**
 * @file tests/unit/test_audio_sink_switch.cpp
 * @brief Default playback sink switching at stream start, on runtime host_audio
 *        toggles in both directions, and at stream end (including a restore that waits
 *        for the original device to return), tested with a fake control.
 */
#include <gtest/gtest.h>

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "src/audio_sink_switch.h"
#include "src/mic_default_switch.h"

namespace {
  struct fake_control_t {
    std::string current_default = "Speakers (Realtek)";
    std::optional<std::string> assigned_sink;
    std::optional<std::string> saved_original;
    bool supports_ownership_restore = true;
    bool original_device_available = true;
    int fail_set_sink_calls = 0;

    std::vector<std::string> set_sink_calls;
    std::vector<std::string> restore_calls;

    int
    set_sink(const std::string &sink) {
      set_sink_calls.push_back(sink);
      if (fail_set_sink_calls > 0) {
        --fail_set_sink_calls;
        return -1;
      }
      if (supports_ownership_restore) {
        // Mirrors Windows set_sink_locked(): captures the current default before switching, and a
        // restore still waiting for its device hands over the original it is holding.
        const auto pending_assigned = assigned_sink;
        const auto pending_original = saved_original;
        saved_original = current_default;
        if (pending_assigned && current_default == *pending_assigned && pending_original) {
          saved_original = pending_original;
        }
        assigned_sink = sink;
      }
      current_default = sink;
      return 0;
    }

    bool
    restore_sink_if_assigned(const std::string &sink) {
      restore_calls.push_back(sink);
      if (!supports_ownership_restore) {
        return false;
      }
      if (!assigned_sink) {
        return true;
      }
      if (current_default == *assigned_sink && saved_original && *saved_original != *assigned_sink) {
        if (!original_device_available) {
          // Mirrors Windows restore_locked(): the device is away, the assignment is kept for the retry.
          return true;
        }
        current_default = *saved_original;
      }
      assigned_sink.reset();
      saved_original.reset();
      return true;
    }

    bool
    has_assigned_sink() const {
      return supports_ownership_restore && assigned_sink.has_value();
    }
  };

  constexpr auto kHostSink = "Speakers (Realtek)";
  constexpr auto kVirtualSink = "virtual-Surround 7.1{steam-guid}";
}  // namespace

namespace {
  class MicDefaultSwitch: public testing::Test {
  protected:
    mic_default_switch::assignment_t assignment;
    const std::array<std::wstring, 3> original { L"desk", L"studio", L"headset" };
    std::array<std::wstring, 3> current = original;
    int unreadable = -1;
    int unwritable = -1;
    int writes = 0;

    bool
    switch_defaults(const std::wstring &target = {}) {
      auto read = [this](int role) -> std::optional<std::wstring> {
        if (role == unreadable) {
          return std::nullopt;
        }
        return current[role];
      };
      auto set = [this](int role, const std::wstring &id) {
        ++writes;
        if (role == unwritable) {
          return false;
        }
        current[role] = id;
        return true;
      };
      return target.empty() ? assignment.restore(read, set) : assignment.assign(target, read, set);
    }
  };
}  // namespace

TEST_F(MicDefaultSwitch, RestoresEachRoleOnceAndPreservesManualChanges) {
  ASSERT_TRUE(switch_defaults(L"cable"));
  EXPECT_EQ(writes, 3);
  current[1] = L"user";
  ASSERT_TRUE(switch_defaults());
  EXPECT_EQ(current[0], original[0]);
  EXPECT_EQ(current[1], L"user");
  EXPECT_EQ(current[2], original[2]);
  EXPECT_TRUE(switch_defaults());
  EXPECT_EQ(writes, 5);
}

TEST_F(MicDefaultSwitch, RequiresCompleteSnapshotBeforeSwitching) {
  unreadable = 2;
  EXPECT_FALSE(switch_defaults(L"cable"));
  EXPECT_TRUE(switch_defaults());
  EXPECT_EQ(writes, 0);
}

TEST_F(MicDefaultSwitch, RollsBackPartialAssignmentAndRetriesOnlyFailedRole) {
  unwritable = 2;
  ASSERT_FALSE(switch_defaults(L"cable"));
  EXPECT_EQ(current[0], L"cable");
  unwritable = 0;
  EXPECT_FALSE(switch_defaults());
  EXPECT_EQ(current[1], original[1]);
  EXPECT_EQ(current[2], original[2]);
  current[1] = L"cable";
  unwritable = -1;
  EXPECT_TRUE(switch_defaults());
  EXPECT_EQ(current[0], original[0]);
  EXPECT_EQ(current[1], L"cable");
}

TEST_F(MicDefaultSwitch, ReconnectInheritsOnlyRolesStillOwned) {
  ASSERT_TRUE(switch_defaults(L"cable"));
  unreadable = 0;
  unwritable = 2;
  ASSERT_FALSE(switch_defaults());
  current[2] = L"user";
  unreadable = unwritable = -1;
  ASSERT_TRUE(switch_defaults(L"new cable"));
  ASSERT_TRUE(switch_defaults());
  EXPECT_EQ(current[0], original[0]);
  EXPECT_EQ(current[1], original[1]);
  EXPECT_EQ(current[2], L"user");
}

TEST_F(MicDefaultSwitch, AlreadySelectedCableIsNotOwned) {
  current[2] = L"cable";
  ASSERT_TRUE(switch_defaults(L"cable"));
  unreadable = 2;
  EXPECT_TRUE(switch_defaults());
  EXPECT_EQ(current[2], L"cable");
  EXPECT_EQ(writes, 4);
}

TEST_F(MicDefaultSwitch, SameCableReconnectKeepsUnavailableOriginal) {
  ASSERT_TRUE(switch_defaults(L"cable"));
  unwritable = 2;
  ASSERT_FALSE(switch_defaults());
  ASSERT_TRUE(switch_defaults(L"cable"));
  unwritable = -1;
  EXPECT_TRUE(switch_defaults());
  EXPECT_EQ(current, original);
}

TEST(AudioSinkSwitch, StartWithHostAudioTrueThenMuteAndRestoreOnRuntimeToggle) {
  fake_control_t control;
  bool restore_sink = false;

  // Stream starts with host_audio = true: default stays on host speakers.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kHostSink, false, restore_sink));
  EXPECT_FALSE(restore_sink);
  EXPECT_EQ(control.current_default, kHostSink);
  EXPECT_TRUE(control.set_sink_calls.empty());

  // Runtime toggle host_audio -> false: switches default to virtual sink.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, false, restore_sink));
  EXPECT_TRUE(restore_sink);
  EXPECT_EQ(control.current_default, kVirtualSink);
  EXPECT_EQ(control.set_sink_calls, (std::vector<std::string> { kVirtualSink }));

  // Runtime toggle host_audio -> true: restores default back to host speakers.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kHostSink, false, restore_sink));
  EXPECT_FALSE(restore_sink);
  EXPECT_EQ(control.current_default, kHostSink);
  EXPECT_FALSE(control.has_assigned_sink());

  // Stream ends: nothing left to restore.
  const auto restore_count_before_stop = control.restore_calls.size();
  audio_sink_switch::restore_on_stop(control, kHostSink, "", restore_sink);
  EXPECT_EQ(control.restore_calls.size(), restore_count_before_stop);
  EXPECT_EQ(control.current_default, kHostSink);
}

TEST(AudioSinkSwitch, StartWithHostAudioTrueMuteMidStreamThenRestoreAtStreamEnd) {
  fake_control_t control;
  bool restore_sink = false;

  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kHostSink, false, restore_sink));
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, false, restore_sink));
  EXPECT_TRUE(restore_sink);
  EXPECT_EQ(control.current_default, kVirtualSink);

  // Stream ends while host_audio is still false: default must return to host speakers.
  audio_sink_switch::restore_on_stop(control, kHostSink, "", restore_sink);
  EXPECT_FALSE(restore_sink);
  EXPECT_EQ(control.current_default, kHostSink);
  EXPECT_FALSE(control.has_assigned_sink());
}

TEST(AudioSinkSwitch, StartWithHostAudioFalseThenUnmuteAndRemuteAndRestoreAtStreamEnd) {
  fake_control_t control;
  bool restore_sink = false;

  // Stream starts with host_audio = false: switches default to virtual sink.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, false, restore_sink));
  EXPECT_TRUE(restore_sink);
  EXPECT_EQ(control.current_default, kVirtualSink);

  // Runtime toggle host_audio -> true: restores default to host speakers.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kHostSink, false, restore_sink));
  EXPECT_FALSE(restore_sink);
  EXPECT_EQ(control.current_default, kHostSink);
  EXPECT_FALSE(control.has_assigned_sink());

  // Runtime toggle host_audio -> false again: switches back to virtual sink.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, false, restore_sink));
  EXPECT_TRUE(restore_sink);
  EXPECT_EQ(control.current_default, kVirtualSink);

  // Stream ends: restores default to host speakers.
  audio_sink_switch::restore_on_stop(control, kHostSink, "", restore_sink);
  EXPECT_FALSE(restore_sink);
  EXPECT_EQ(control.current_default, kHostSink);
}

TEST(AudioSinkSwitch, KeepSinkDefaultPreservesPreStreamOriginalAcrossToggles) {
  fake_control_t control;
  // Simulate pre-stream default being restored accurately across keep_sink_default transitions.
  control.current_default = kHostSink;
  bool restore_sink = false;

  // Start with host_audio = true and keep_sink_default = true.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kHostSink, true, restore_sink));
  EXPECT_FALSE(restore_sink);
  EXPECT_TRUE(control.has_assigned_sink());
  EXPECT_EQ(control.current_default, kHostSink);

  // Toggle -> false: restores prior assignment first so saved_original is kHostSink, not overwritten.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, true, restore_sink));
  EXPECT_TRUE(restore_sink);
  EXPECT_EQ(control.current_default, kVirtualSink);
  EXPECT_EQ(control.saved_original, std::optional<std::string>(kHostSink));

  // Toggle -> true: restores kHostSink, then re-arms keep_sink_default on kHostSink.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kHostSink, true, restore_sink));
  EXPECT_FALSE(restore_sink);
  EXPECT_EQ(control.current_default, kHostSink);
  EXPECT_TRUE(control.has_assigned_sink());
  EXPECT_EQ(control.saved_original, std::optional<std::string>(kHostSink));

  // Stream ends: restores cleanly to kHostSink without bouncing back to virtual.
  audio_sink_switch::restore_on_stop(control, kHostSink, "", restore_sink);
  EXPECT_FALSE(restore_sink);
  EXPECT_FALSE(control.has_assigned_sink());
  EXPECT_EQ(control.current_default, kHostSink);
}

TEST(AudioSinkSwitch, FailedVirtualSwitchDoesNotMarkRestoreSink) {
  fake_control_t control;
  control.fail_set_sink_calls = 1;
  bool restore_sink = false;

  EXPECT_FALSE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, false, restore_sink));
  EXPECT_FALSE(restore_sink);
  EXPECT_EQ(control.current_default, kHostSink);
}

TEST(AudioSinkSwitch, RespectsUserDefaultChangeOnRuntimeUnmute) {
  fake_control_t control;
  bool restore_sink = false;

  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, false, restore_sink));
  EXPECT_EQ(control.current_default, kVirtualSink);

  // User manually switches Windows default away from the virtual sink mid-stream.
  control.current_default = "USB Headphones";

  // Runtime toggle host_audio -> true must not clobber the user's chosen device.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kHostSink, false, restore_sink));
  EXPECT_FALSE(restore_sink);
  EXPECT_EQ(control.current_default, "USB Headphones");
  EXPECT_FALSE(control.has_assigned_sink());
}

TEST(AudioSinkSwitch, FallbackPlatformWithoutOwnershipRestoreSwitchesBothDirections) {
  fake_control_t control;
  control.supports_ownership_restore = false;
  bool restore_sink = false;

  // Start host_audio = true with keep_sink_default = false.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kHostSink, false, restore_sink));
  EXPECT_FALSE(restore_sink);
  EXPECT_TRUE(control.set_sink_calls.empty());

  // Toggle -> false.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, false, restore_sink));
  EXPECT_TRUE(restore_sink);
  EXPECT_EQ(control.current_default, kVirtualSink);

  // Toggle -> true (keep_sink_default = true should not call set_sink twice).
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kHostSink, true, restore_sink));
  EXPECT_FALSE(restore_sink);
  EXPECT_EQ(control.current_default, kHostSink);
  EXPECT_EQ(control.set_sink_calls, (std::vector<std::string> { kVirtualSink, kHostSink }));

  // Toggle -> false, then stream end restores via set_sink.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, true, restore_sink));
  EXPECT_EQ(control.current_default, kVirtualSink);
  audio_sink_switch::restore_on_stop(control, kHostSink, "", restore_sink);
  EXPECT_FALSE(restore_sink);
  EXPECT_EQ(control.current_default, kHostSink);
}

TEST(AudioSinkSwitch, PendingRestoreKeepsTheAssignmentUntilTheDeviceReturns) {
  fake_control_t control;
  bool restore_sink = false;

  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, false, restore_sink));
  ASSERT_TRUE(restore_sink);
  ASSERT_EQ(control.current_default, kVirtualSink);

  // The stream ends while the display the host sink is attached to is off: the restore cannot reach the device.
  control.original_device_available = false;
  const auto set_sink_count_before_stop = control.set_sink_calls.size();
  EXPECT_TRUE(audio_sink_switch::restore_on_stop(control, kHostSink, "", restore_sink));
  EXPECT_FALSE(restore_sink);
  // no fallback that would assign the virtual sink again and drop the pending restore
  EXPECT_EQ(control.set_sink_calls.size(), set_sink_count_before_stop);
  EXPECT_EQ(control.current_default, kVirtualSink);
  EXPECT_TRUE(control.has_assigned_sink());
  EXPECT_EQ(control.saved_original, std::optional<std::string>(kHostSink));

  // The device returns: the retry finishes the restore.
  control.original_device_available = true;
  EXPECT_TRUE(control.restore_sink_if_assigned(kHostSink));
  EXPECT_EQ(control.current_default, kHostSink);
  EXPECT_FALSE(control.has_assigned_sink());

  // Nothing is left to wait for.
  EXPECT_FALSE(audio_sink_switch::restore_on_stop(control, kHostSink, "", restore_sink));
}

TEST(AudioSinkSwitch, NewStreamTakesOverPendingRestoreAndKeepsTheTrueOriginal) {
  fake_control_t control;
  bool restore_sink = false;

  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, false, restore_sink));
  control.original_device_available = false;
  ASSERT_TRUE(audio_sink_switch::restore_on_stop(control, kHostSink, "", restore_sink));
  ASSERT_TRUE(control.has_assigned_sink());

  // The next stream starts while the device is still away, so its host sink reads as the virtual one.
  // The pending restore is tried once more, then the new assignment replaces it: the default that
  // assignment captures is the virtual sink, so the true original has to be inherited.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kVirtualSink, kVirtualSink, true, restore_sink));
  EXPECT_EQ(control.restore_calls.size(), 2u);
  EXPECT_EQ(control.current_default, kVirtualSink);
  EXPECT_EQ(control.saved_original, std::optional<std::string>(kHostSink));
  EXPECT_TRUE(control.has_assigned_sink());

  // That stream ends after the device returned: the host speakers come back.
  control.original_device_available = true;
  EXPECT_FALSE(audio_sink_switch::restore_on_stop(control, kVirtualSink, "", restore_sink));
  EXPECT_EQ(control.current_default, kHostSink);
  EXPECT_FALSE(control.has_assigned_sink());
}

TEST(AudioSinkSwitch, PendingRestoreDoesNotFightAUserChoice) {
  fake_control_t control;
  bool restore_sink = false;

  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, false, restore_sink));
  control.original_device_available = false;
  ASSERT_TRUE(audio_sink_switch::restore_on_stop(control, kHostSink, "", restore_sink));
  ASSERT_TRUE(control.has_assigned_sink());

  // The user picks another device while the restore waits: the retry leaves it alone and forgets the assignment.
  control.current_default = "USB Headphones";
  control.original_device_available = true;
  EXPECT_TRUE(control.restore_sink_if_assigned(kHostSink));
  EXPECT_EQ(control.current_default, "USB Headphones");
  EXPECT_FALSE(control.has_assigned_sink());
}

TEST(AudioSinkSwitch, StreamOnThePendingSinkKeepsTheTrueOriginalWithKeepSinkDefaultOff) {
  fake_control_t control;
  bool restore_sink = false;

  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, false, restore_sink));
  control.original_device_available = false;
  ASSERT_TRUE(audio_sink_switch::restore_on_stop(control, kHostSink, "", restore_sink));
  ASSERT_TRUE(control.has_assigned_sink());

  // The next stream captures the host sink, which reads as the virtual one, with keep_sink_default off.
  // The waiting assignment is taken over through set_sink() so its original survives and no retry moves
  // the default away from what the stream captures.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kVirtualSink, kVirtualSink, false, restore_sink));
  EXPECT_EQ(control.set_sink_calls, (std::vector<std::string> { kVirtualSink, kVirtualSink }));
  EXPECT_EQ(control.current_default, kVirtualSink);
  EXPECT_EQ(control.saved_original, std::optional<std::string>(kHostSink));
  EXPECT_TRUE(control.has_assigned_sink());

  // That stream ends once the device is back.
  control.original_device_available = true;
  EXPECT_FALSE(audio_sink_switch::restore_on_stop(control, kVirtualSink, "", restore_sink));
  EXPECT_EQ(control.current_default, kHostSink);
  EXPECT_FALSE(control.has_assigned_sink());
}

TEST(AudioSinkSwitch, FailedTakeOverKeepsThePendingRestore) {
  fake_control_t control;
  bool restore_sink = false;

  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, false, restore_sink));
  control.original_device_available = false;
  ASSERT_TRUE(audio_sink_switch::restore_on_stop(control, kHostSink, "", restore_sink));
  ASSERT_TRUE(control.has_assigned_sink());

  // Runtime unmute onto the host sink while its device is away: the take-over set_sink() fails and
  // the caller ignores the error. The pending assignment has to survive for the restore at stream end.
  control.fail_set_sink_calls = 1;
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kHostSink, true, restore_sink));
  EXPECT_EQ(control.current_default, kVirtualSink);
  EXPECT_TRUE(control.has_assigned_sink());
  EXPECT_EQ(control.saved_original, std::optional<std::string>(kHostSink));

  // Stream end with the device still away: still pending, restored once the device is back.
  EXPECT_TRUE(audio_sink_switch::restore_on_stop(control, kHostSink, "", restore_sink));
  control.original_device_available = true;
  EXPECT_TRUE(control.restore_sink_if_assigned(kHostSink));
  EXPECT_EQ(control.current_default, kHostSink);
  EXPECT_FALSE(control.has_assigned_sink());
}
