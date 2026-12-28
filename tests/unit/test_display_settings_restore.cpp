#include <algorithm>

#include <gtest/gtest.h>

#include "src/logging_severity.h"
#include "src/display_device/configure_result.h"
#include "src/platform/windows/display_device/settings_restore.h"

boost::log::sources::severity_logger<int> info;
boost::log::sources::severity_logger<int> warning;
boost::log::sources::severity_logger<int> error;
boost::log::sources::severity_logger<int> fatal;

namespace display_device {
  namespace {

    const display_mode_t mode { { 2560, 1440 }, { 60, 1 } };
    const active_topology_t dummy_only { { "dummy" } };
    const active_topology_t extended { { "dummy" }, { "monitor" } };
    const active_topology_t cloned { { "dummy", "monitor" } };
    const active_topology_t monitor_only { { "monitor" } };
    constexpr auto is_dummy = [](const auto &entry) { return entry.first == "dummy"; };

    TEST(PrivacyResume, RebuiltVirtualDisplayRetainsSavedPrimary) {
      display_restore_state_t state {};
      state.topology.initial = { { "old" }, { "panel" } };
      state.topology.modified = { { "old" } };
      state.exclusive_primary = "old";
      state.original_primary_display = "panel";
      state.replace_vdd_id("old", "new");
      EXPECT_EQ(state.topology.initial.front().front(), "new");
      EXPECT_EQ(state.topology.modified.front().front(), "new");
      EXPECT_EQ(state.exclusive_primary, "new");
      EXPECT_EQ(state.original_primary_display, "panel");
    }

    struct display_api_mock_t {
      active_topology_t current_topology;
      std::vector<active_topology_t> topology_writes;
      device_display_mode_map_t mode_writes;
      device_display_mode_map_t live_modes;
      hdr_state_map_t hdr_writes;
      std::vector<std::string> primary_writes;
      std::vector<active_topology_t> primary_write_layouts;
      bool modes_succeed = true;
      bool primary_succeeds = true;
      boost::optional<device_info_map_t> available_devices;
    } display_api;

    class DisplaySettingsRestore: public testing::Test {
    protected:
      void
      SetUp() override {
        display_api = {};
      }
    };

  }  // namespace

  device_display_mode_map_t
  get_current_display_modes(const std::unordered_set<std::string> &ids) {
    device_display_mode_map_t modes;
    for (const auto &id : ids) {
      if (display_api.live_modes.contains(id)) modes.emplace(id, display_api.live_modes.at(id));
    }
    return modes;
  }

  TEST(DisplayPreparation, OnlyOptionalSettingsCanProbeWhileDeferred) {
    using result_t = display_configure_result_t;
    using code = result_t::result_e;
    const result_t baseline { code::baseline_pending };
    EXPECT_TRUE(baseline.retryable());
    EXPECT_FALSE(baseline.can_probe());
    const result_t optional { code::deferred_retry };
    EXPECT_TRUE(optional.retryable());
    EXPECT_TRUE(optional.can_probe());
    const result_t ready { code::success };
    EXPECT_FALSE(ready.retryable());
    EXPECT_TRUE(ready.can_probe());
    const result_t failed { code::privacy_screen_fail };
    EXPECT_FALSE(failed.retryable());
    EXPECT_FALSE(failed.can_probe());
  }

  TEST_F(DisplaySettingsRestore, ExistingVddDoesNotHideTheOriginalDesktopOrOverwriteItOnResume) {
    device_info_map_t devices {
      { "dummy", { "DISPLAY1", "VDD", device_state_e::active } },
      { "monitor", { "DISPLAY2", "Panel", device_state_e::primary } }
    };
    display_restore_state_t saved {};
    display_restore_state_t stale { { dummy_only, dummy_only } };
    ASSERT_TRUE(stale.capture_exclusive_baseline(extended, devices, "VDD", false));
    EXPECT_EQ(stale.topology.initial, extended);
    ASSERT_TRUE(saved.capture_exclusive_baseline(extended, devices, "VDD", false));
    EXPECT_EQ(saved.topology.initial, extended);
    EXPECT_EQ(saved.exclusive_primary, "monitor");
    devices.at("monitor").device_state = device_state_e::inactive;
    devices.at("dummy").device_state = device_state_e::primary;
    ASSERT_TRUE(saved.capture_exclusive_baseline(dummy_only, devices, "VDD", false));
    EXPECT_EQ(saved.topology.initial, extended);
    EXPECT_EQ(saved.topology.modified, dummy_only);
    EXPECT_EQ(saved.exclusive_primary, "monitor");
  }

  TEST_F(DisplaySettingsRestore, PartialCcdReadIsNotAHeadlessBaseline) {
    device_info_map_t devices { { "dummy", { "DISPLAY1", "VDD", device_state_e::primary } } };
    display_restore_state_t saved {};
    EXPECT_FALSE(saved.capture_exclusive_baseline(extended, devices, "VDD", false));
    EXPECT_FALSE(saved.capture_exclusive_baseline({}, devices, "VDD", false));
    EXPECT_TRUE(saved.capture_exclusive_baseline(dummy_only, devices, "VDD", false));
    EXPECT_TRUE(saved.topology.initial.empty());
    EXPECT_TRUE(saved.exclusive_primary.empty());
    devices.emplace("monitor", device_info_t { "DISPLAY2", "Panel", device_state_e::active });
    EXPECT_FALSE(saved.capture_exclusive_baseline(dummy_only, devices, "VDD", false));
  }

  class ExclusiveRestore: public DisplaySettingsRestore {
  protected:
    display_restore_state_t saved { { monitor_only, dummy_only }, {}, {}, {}, "monitor" };
    device_info_map_t desktop {
      { "monitor", { "DISPLAY1", "Panel", device_state_e::primary } },
      { "dummy", { "DISPLAY2", "VDD", device_state_e::inactive } }
    };
    nlohmann::json persisted = saved;
    std::string calls;
    bool write_ok = true;
    bool remove_ok = true;

    bool run(vdd_cleanup_e cleanup = vdd_cleanup_e::remove) {
      return saved.restore_exclusive("VDD", cleanup, [&]() {
        calls += "restore ";
        bool changed = false;
        return restore_display_settings(saved, saved.topology, changed).success;
      }, [&]() {
        calls += "save ";
        if (write_ok) persisted = saved;
        return write_ok;
      }, [&]() {
        calls += "remove ";
        if (remove_ok) display_api.available_devices->erase("dummy");
        return remove_ok;
      });
    }
  };

  TEST_F(ExclusiveRestore, RestartBetweenSwitchAndApplyUsesLiveTopologyAndLegacySnapshot) {
    display_restore_state_t before {};
    auto initial = desktop;
    initial.erase("dummy");
    ASSERT_TRUE(before.capture_exclusive_baseline(monitor_only, initial, "VDD", true));
    persisted = before;
    ASSERT_EQ(persisted.at("privacy_primary"), "monitor");
    ASSERT_FALSE(persisted.contains("vdd_cleanup_pending"));
    ASSERT_FALSE(persisted.contains("ordinary_vdd"));
    saved = persisted.get<display_restore_state_t>();
    display_api.current_topology = dummy_only;
    display_api.available_devices = desktop;
    ASSERT_TRUE(run());
    EXPECT_EQ(display_api.current_topology, monitor_only);
    EXPECT_EQ(calls, "restore save remove ");
  }

  TEST_F(ExclusiveRestore, PrivacyLeaseReleasePreservesTheOnlyPreexistingOutput) {
    device_info_map_t only { { "dummy", { "DISPLAY1", "VDD", device_state_e::primary } } };
    display_restore_state_t original {};
    ASSERT_TRUE(original.capture_exclusive_baseline(dummy_only, only, "VDD", true));
    persisted = original;
    saved = persisted.get<display_restore_state_t>();
    ASSERT_EQ(saved.topology.initial, dummy_only);
    ASSERT_EQ(saved.exclusive_primary, "dummy");
    EXPECT_FALSE(saved.ordinary_vdd);
    display_api.current_topology = dummy_only;
    display_api.available_devices = only;
    EXPECT_TRUE(run());
    EXPECT_EQ(calls, "restore ");
    EXPECT_TRUE(display_api.available_devices->contains("dummy"));
  }

  TEST_F(ExclusiveRestore, OriginalActiveVddReturnsWithTheDesktopEvenWhenNonresident) {
    saved.topology = { extended, dummy_only };
    display_api.current_topology = dummy_only;
    display_api.available_devices = desktop;
    display_api.available_devices->at("dummy").device_state = device_state_e::active;
    ASSERT_TRUE(run());
    EXPECT_EQ(display_api.current_topology, extended);
    EXPECT_EQ(calls, "restore ");
    EXPECT_TRUE(display_api.available_devices->contains("dummy"));
  }

  TEST_F(ExclusiveRestore, TopologyFilteringRespectsOriginalMembershipAcrossAnIdentityChange) {
    EXPECT_FALSE(saved.keep_vdd_in_topology(desktop, "VDD", false));
    EXPECT_TRUE(saved.keep_vdd_in_topology(desktop, "VDD", true));
    saved.topology.initial = extended;
    EXPECT_TRUE(saved.keep_vdd_in_topology(desktop, "VDD", false));
    saved.replace_vdd_id("dummy", "replacement");
    EXPECT_FALSE(saved.keep_vdd_in_topology(desktop, "VDD", false));
    desktop.emplace("replacement", desktop.at("dummy"));
    desktop.erase("dummy");
    EXPECT_TRUE(saved.keep_vdd_in_topology(desktop, "VDD", false));
  }

  TEST_F(ExclusiveRestore, UnchangedExtendedDesktopKeepsItsVddWithoutSwitching) {
    saved.topology = { extended, extended };
    display_api.current_topology = extended;
    display_api.available_devices = desktop;
    display_api.available_devices->at("dummy").device_state = device_state_e::active;
    EXPECT_TRUE(run());
    EXPECT_TRUE(display_api.topology_writes.empty());
    EXPECT_EQ(calls, "restore ");
  }

  TEST_F(ExclusiveRestore, OnlyOrdinaryBaselinesAllowManualDiscardAfterRestart) {
    display_restore_state_t state {};
    ASSERT_TRUE(state.capture_exclusive_baseline(monitor_only, desktop, "VDD", false));
    persisted = state;
    state = persisted.get<display_restore_state_t>();
    EXPECT_TRUE(state.ordinary_vdd);
    ASSERT_TRUE(state.capture_exclusive_baseline(monitor_only, desktop, "VDD", true));
    persisted = state;
    EXPECT_FALSE(persisted.contains("ordinary_vdd"));
    state = persisted.get<display_restore_state_t>();
    EXPECT_FALSE(state.ordinary_vdd);
    ASSERT_TRUE(state.capture_exclusive_baseline(monitor_only, desktop, "VDD", false));
    EXPECT_FALSE(state.ordinary_vdd);
  }

  TEST_F(ExclusiveRestore, NoLayoutWriteWhenCrashRecoveryCannotReadTheLivePaths) {
    saved.topology = { monitor_only, monitor_only };
    EXPECT_FALSE(run());
    EXPECT_TRUE(calls.empty());
    EXPECT_TRUE(display_api.topology_writes.empty());
  }

  TEST_F(ExclusiveRestore, MissingOriginalAndFailedQueryStayPendingAcrossRestart) {
    display_api.current_topology = dummy_only;
    EXPECT_FALSE(run());  // CCD unavailable.
    display_api.available_devices = desktop;
    display_api.available_devices->erase("monitor");
    display_api.available_devices->emplace("other", device_info_t { "DISPLAY3", "Unrelated", device_state_e::primary });
    EXPECT_FALSE(run());
    saved = persisted.get<display_restore_state_t>();
    display_api.available_devices = desktop;
    display_api.available_devices->at("monitor").device_state = device_state_e::inactive;
    EXPECT_FALSE(run());
    EXPECT_EQ(calls, "restore restore restore ");
    display_api.available_devices->at("monitor").device_state = device_state_e::active;
    EXPECT_TRUE(run());
    EXPECT_EQ(calls, "restore restore restore restore save remove ");
  }

  TEST_F(ExclusiveRestore, FailedRemovalRetriesOnlyCleanupAcrossRestart) {
    display_api.available_devices = desktop;
    remove_ok = false;
    EXPECT_FALSE(run());
    EXPECT_EQ(calls, "restore save remove ");
    saved = persisted.get<display_restore_state_t>();
    ASSERT_TRUE(saved.vdd_cleanup_pending);
    display_api.available_devices.reset();
    EXPECT_FALSE(run());
    EXPECT_EQ(calls, "restore save remove ");
    display_api.available_devices = desktop;
    remove_ok = true;
    EXPECT_TRUE(run());
    EXPECT_EQ(calls, "restore save remove remove ");
  }

  TEST_F(ExclusiveRestore, NewOwnerCanTakeOverFailedCleanupWithoutAnotherRemoval) {
    display_api.available_devices = desktop;
    remove_ok = false;
    ASSERT_FALSE(run());
    saved = persisted.get<display_restore_state_t>();
    ASSERT_TRUE(saved.vdd_cleanup_pending);
    display_api.available_devices.reset();
    EXPECT_FALSE(run(vdd_cleanup_e::handoff));
    display_api.available_devices = desktop;
    EXPECT_TRUE(run(vdd_cleanup_e::handoff));
    EXPECT_EQ(calls, "restore save remove ");
  }

  TEST_F(ExclusiveRestore, ReplacementIsNotTheCleanupTargetEvenWhenItHasTheSameName) {
    display_api.available_devices = desktop;
    remove_ok = false;
    ASSERT_FALSE(run());
    ASSERT_EQ(persisted.at("cleanup_vdd_id"), "dummy");
    auto &devices = *display_api.available_devices;
    devices.erase("dummy");
    devices.emplace("tray", device_info_t { "DISPLAY3", "VDD", device_state_e::inactive });
    for (const auto state : { device_state_e::inactive, device_state_e::active }) {
      saved = persisted.get<display_restore_state_t>();
      devices.at("tray").device_state = state;
      EXPECT_TRUE(run());
      EXPECT_EQ(calls, "restore save remove ");
    }
  }

  TEST_F(ExclusiveRestore, HandoffCannotAdoptReactivatedTemporaryVdd) {
    display_api.available_devices = desktop;
    remove_ok = false;
    ASSERT_FALSE(run());
    display_api.available_devices->at("dummy").device_state = device_state_e::active;
    EXPECT_FALSE(run(vdd_cleanup_e::handoff));
    EXPECT_FALSE(saved.vdd_cleanup_pending);
    EXPECT_EQ(calls, "restore save remove ");
    display_api.available_devices = desktop;
    remove_ok = true;
    EXPECT_TRUE(run());
    EXPECT_EQ(calls, "restore save remove restore save remove ");
  }

  TEST_F(ExclusiveRestore, ReplacementAfterAFailedHandoffDoesNotReplayTheOldLayout) {
    display_api.available_devices = desktop;
    remove_ok = false;
    ASSERT_FALSE(run());
    auto &devices = *display_api.available_devices;
    devices.at("dummy").device_state = device_state_e::active;
    ASSERT_FALSE(run(vdd_cleanup_e::handoff));
    devices.erase("dummy");
    devices.emplace("tray", device_info_t { "DISPLAY3", "VDD", device_state_e::active });
    EXPECT_TRUE(run());
    EXPECT_EQ(calls, "restore save remove ");
  }

  TEST_F(ExclusiveRestore, AmbiguousDeviceIdentityCannotAuthorizeUntargetedRemoval) {
    display_api.available_devices = desktop;
    display_api.available_devices->emplace("other", device_info_t { "DISPLAY3", "VDD", device_state_e::inactive });
    EXPECT_FALSE(run());
    EXPECT_EQ(calls, "restore ");
  }

  TEST_F(ExclusiveRestore, LegacyPendingCleanupDoesNotRemoveUnknownReplacement) {
    display_api.available_devices = desktop;
    persisted["vdd_cleanup_pending"] = true;
    saved = persisted.get<display_restore_state_t>();
    auto &devices = *display_api.available_devices;
    devices.erase("dummy");
    devices.emplace("tray", device_info_t { "DISPLAY3", "VDD", device_state_e::inactive });
    EXPECT_TRUE(run());
    EXPECT_TRUE(calls.empty());
  }

  TEST_F(ExclusiveRestore, HandoffRefusesAnUnrelatedReplacementDisplay) {
    display_api.available_devices = desktop;
    remove_ok = false;
    ASSERT_FALSE(run());
    display_api.available_devices->erase("monitor");
    display_api.available_devices->emplace("other", device_info_t { "DISPLAY3", "Other", device_state_e::primary });
    EXPECT_FALSE(run(vdd_cleanup_e::handoff));
    EXPECT_FALSE(saved.vdd_cleanup_pending);
    EXPECT_EQ(calls, "restore save remove ");
  }

  TEST_F(ExclusiveRestore, CleanupVerifiesDepartureAndHandlesLostAcknowledgement) {
    display_api.available_devices = desktop;
    EXPECT_FALSE(saved.restore_exclusive("VDD", vdd_cleanup_e::remove, [] { return true; }, [] { return true; }, [] { return true; }));
    display_api.available_devices->erase("dummy");
    EXPECT_TRUE(run());
    EXPECT_TRUE(calls.empty());
  }

  TEST_F(ExclusiveRestore, NeverRemoveAnActiveOrResidentVddOrProceedAfterFailedSave) {
    display_api.available_devices = desktop;
    display_api.available_devices->at("dummy").device_state = device_state_e::active;
    EXPECT_FALSE(run());
    EXPECT_TRUE(run(vdd_cleanup_e::keep));
    EXPECT_EQ(calls, "restore restore ");
    display_api.available_devices = desktop;
    write_ok = false;
    EXPECT_FALSE(run());
    EXPECT_EQ(calls, "restore restore restore save ");
    EXPECT_FALSE(saved.vdd_cleanup_pending);
  }

  TEST_F(ExclusiveRestore, HotplugDuringCleanupRechecksOriginalBeforeAnotherRemoval) {
    display_api.available_devices = desktop;
    remove_ok = false;
    EXPECT_FALSE(run());
    display_api.available_devices->erase("monitor");
    EXPECT_FALSE(run());
    EXPECT_FALSE(saved.vdd_cleanup_pending);
    EXPECT_EQ(calls, "restore save remove ");
    display_api.available_devices = desktop;
    remove_ok = true;
    EXPECT_TRUE(run());
    EXPECT_EQ(calls, "restore save remove restore save remove ");
  }

  TEST_F(DisplaySettingsRestore, CompletingDeferredBaselinePreservesFirstModeAndAddsSecondDisplay) {
    device_display_mode_map_t baseline { { "dummy", mode } };
    display_api.live_modes = { { "dummy", { { 800, 600 }, { 60, 1 } } }, { "monitor", { { 3840, 2160 }, { 120, 1 } } } };
    ASSERT_TRUE(complete_mode_baseline(baseline, get_device_ids_from_topology(extended)));
    EXPECT_EQ(baseline.at("dummy").resolution.width, 2560u);
    EXPECT_EQ(baseline.at("monitor").resolution.width, 3840u);
    EXPECT_EQ(baseline.at("monitor").refresh_rate.numerator, 120u);
    EXPECT_EQ(baseline.at("monitor").refresh_rate.denominator, 1u);
  }

  TEST_F(DisplaySettingsRestore, MissingDisplayModeDoesNotCreateZeroBaseline) {
    device_display_mode_map_t baseline { { "dummy", mode } };
    EXPECT_FALSE(complete_mode_baseline(baseline, get_device_ids_from_topology(extended)));
    EXPECT_FALSE(baseline.contains("monitor"));
  }

  active_topology_t
  get_current_topology() {
    return display_api.current_topology;
  }

  bool
  is_topology_the_same(const active_topology_t &a, const active_topology_t &b) {
    return std::is_permutation(a.begin(), a.end(), b.begin(), b.end(), [](const auto &lhs, const auto &rhs) {
      return std::is_permutation(lhs.begin(), lhs.end(), rhs.begin(), rhs.end());
    });
  }

  bool
  is_topology_valid(const active_topology_t &topology) {
    return !topology.empty();
  }

  std::unordered_set<std::string>
  get_device_ids_from_topology(const active_topology_t &topology) {
    std::unordered_set<std::string> ids;
    for (const auto &group : topology) {
      ids.insert(group.begin(), group.end());
    }
    return ids;
  }

  std::unordered_set<std::string>
  get_newly_enabled_devices_from_topology(const active_topology_t &previous, const active_topology_t &next) {
    auto enabled = get_device_ids_from_topology(next);
    for (const auto &id : get_device_ids_from_topology(previous)) {
      enabled.erase(id);
    }
    return enabled;
  }

  bool
  set_topology(const active_topology_t &topology) {
    if (is_topology_the_same(display_api.current_topology, topology)) {
      return true;
    }
    display_api.topology_writes.push_back(topology);
    display_api.current_topology = topology;
    return true;
  }

  bool
  set_display_modes(const device_display_mode_map_t &modes) {
    display_api.mode_writes = modes;
    return display_api.modes_succeed;
  }

  bool
  set_hdr_states(const hdr_state_map_t &states) {
    display_api.hdr_writes = states;
    return true;
  }

  bool
  is_primary_device(const std::string &device_id) {
    return !display_api.primary_writes.empty() && display_api.primary_writes.back() == device_id;
  }

  bool
  set_as_primary_device(const std::string &device_id) {
    display_api.primary_writes.push_back(device_id);
    display_api.primary_write_layouts.push_back(display_api.current_topology);
    return display_api.primary_succeeds && get_device_ids_from_topology(display_api.current_topology).contains(device_id);
  }

  boost::optional<device_info_map_t>
  enum_available_devices_checked() {
    return display_api.available_devices;
  }

  TEST_F(DisplaySettingsRestore, ExclusiveStreamReenablesThePhysicalOutputBeforeRestoringItsPrimary) {
    display_api.current_topology = dummy_only;
    display_restore_state_t saved { { monitor_only, dummy_only }, "monitor", {}, {}, "monitor" };
    bool data_modified = false;
    EXPECT_TRUE(restore_display_settings(saved, saved.topology, data_modified).success);
    EXPECT_EQ(display_api.topology_writes, (std::vector<active_topology_t> { monitor_only }));
    EXPECT_EQ(display_api.primary_writes, (std::vector<std::string> { "monitor" }));
    EXPECT_EQ(display_api.current_topology, monitor_only);
  }

  TEST_F(DisplaySettingsRestore, RestoresWorkingPrimaryBeforeReturningToInitialLayout) {
    const active_topology_t working { { "dummy" }, { "monitor" }, { "stream" } };
    display_api.current_topology = working;
    display_restore_state_t saved { { extended, working }, "monitor", {}, {} };
    bool data_modified = false;

    EXPECT_TRUE(restore_display_settings(saved, saved.topology, data_modified).success);

    EXPECT_EQ(display_api.primary_writes, (std::vector<std::string> { "monitor" }));
    EXPECT_EQ(display_api.primary_write_layouts, (std::vector<active_topology_t> { working }));
    EXPECT_EQ(display_api.current_topology, extended);
    EXPECT_TRUE(saved.original_primary_display.empty());
  }

  TEST_F(DisplaySettingsRestore, DefersInactivePrimaryUntilItIsEnabledInInitialLayout) {
    display_api.current_topology = dummy_only;
    display_restore_state_t saved { { extended, dummy_only }, "monitor", {}, {} };
    bool data_modified = false;

    EXPECT_TRUE(restore_display_settings(saved, saved.topology, data_modified).success);

    EXPECT_EQ(display_api.primary_writes, (std::vector<std::string> { "monitor" }));
    EXPECT_EQ(display_api.primary_write_layouts, (std::vector<active_topology_t> { extended }));
    EXPECT_TRUE(saved.original_primary_display.empty());
  }

  TEST_F(DisplaySettingsRestore, ReenablesAnInactiveSavedPrimaryAfterTheWorkingLayoutIsRemoved) {
    display_api.current_topology = dummy_only;
    display_restore_state_t saved { { extended, { { "virtual" } } }, "monitor", {}, {} };
    const topology_pair_t after_virtual_display_removal { extended, {} };
    bool data_modified = false;

    EXPECT_TRUE(restore_display_settings(saved, after_virtual_display_removal, data_modified).success);

    EXPECT_EQ(display_api.topology_writes, (std::vector<active_topology_t> { extended }));
    EXPECT_EQ(display_api.primary_writes, (std::vector<std::string> { "monitor" }));
    EXPECT_TRUE(saved.original_primary_display.empty());
    EXPECT_TRUE(data_modified);
  }

  TEST_F(DisplaySettingsRestore, RestoresSurvivingLayoutAfterSavedPhysicalPrimaryIsUnplugged) {
    display_api.current_topology = dummy_only;
    display_restore_state_t saved { { extended, dummy_only }, "monitor", {}, {} };
    const topology_pair_t after_unplug { dummy_only, dummy_only };
    bool data_modified = false;

    EXPECT_TRUE(restore_display_settings(saved, after_unplug, data_modified).success);

    EXPECT_EQ(display_api.current_topology, dummy_only);
    EXPECT_TRUE(display_api.primary_writes.empty());
    EXPECT_TRUE(saved.original_primary_display.empty());
    EXPECT_TRUE(data_modified);
  }

  TEST_F(DisplaySettingsRestore, DiscardsFailedPrimaryRestoreOnlyAfterConfirmingRemoval) {
    display_api.current_topology = extended;
    display_api.primary_succeeds = false;
    display_restore_state_t saved { { extended, extended }, "monitor", {}, {} };
    bool data_modified = false;

    EXPECT_FALSE(restore_display_settings(saved, saved.topology, data_modified).success);
    EXPECT_EQ(saved.original_primary_display, "monitor");
    EXPECT_FALSE(data_modified);

    display_api.primary_writes.clear();
    display_api.available_devices = device_info_map_t { { "dummy", {} } };
    EXPECT_TRUE(restore_display_settings(saved, saved.topology, data_modified).success);
    EXPECT_EQ(display_api.primary_writes, (std::vector<std::string> { "monitor" }));
    EXPECT_TRUE(saved.original_primary_display.empty());
    EXPECT_TRUE(data_modified);
  }

  // googletest-primer-d72f9c8-20261121, Simple Tests and Test Fixtures.
  TEST_F(DisplaySettingsRestore, PhysicalDisplayReturnsWithoutReplayingSavedTopology) {
    display_api.current_topology = extended;
    display_restore_state_t saved { { dummy_only, dummy_only }, {}, { { "dummy", mode } }, { { "dummy", hdr_state_e::disabled } } };
    bool data_modified = false;

    EXPECT_TRUE(restore_display_settings(saved, saved.topology, data_modified).success);

    EXPECT_TRUE(display_api.topology_writes.empty());
    EXPECT_EQ(display_api.current_topology, extended);
    EXPECT_EQ(display_api.mode_writes.size(), 1u);
    EXPECT_TRUE(display_api.mode_writes.contains("dummy"));
    EXPECT_EQ(display_api.hdr_writes, (hdr_state_map_t { { "dummy", hdr_state_e::disabled } }));
    EXPECT_TRUE(saved.original_modes.empty());
    EXPECT_TRUE(saved.original_hdr_states.empty());
    EXPECT_TRUE(data_modified);
  }

  TEST_F(DisplaySettingsRestore, ExcludesStandaloneAndTemporaryVirtualTargets) {
    device_display_mode_map_t modes { { "dummy", mode } };
    filter_persisted_modes(modes, dummy_only, true, is_dummy);
    EXPECT_TRUE(modes.empty());

    modes = { { "monitor", mode }, { "dummy", mode } };
    filter_persisted_modes(modes, cloned, false, is_dummy);
    EXPECT_EQ(modes.size(), 1u);
    EXPECT_TRUE(modes.contains("monitor"));
  }

  TEST_F(DisplaySettingsRestore, FirstDesktopSnapshotKeepsOnlyVirtualTargetsClonedWithPhysicalDisplays) {
    const active_topology_t topology { { "monitor", "dummy" }, { "other_vdd" } };
    device_display_mode_map_t modes { { "monitor", mode }, { "dummy", mode }, { "other_vdd", mode } };
    filter_persisted_modes(modes, topology, true, [](const auto &entry) { return entry.first != "monitor"; });
    EXPECT_TRUE(modes.contains("monitor"));
    EXPECT_TRUE(modes.contains("dummy"));
    EXPECT_FALSE(modes.contains("other_vdd"));
  }

  TEST_F(DisplaySettingsRestore, RestoresBothTargetsOfPersistentCloneWithoutSwitchingTopology) {
    display_api.current_topology = cloned;
    const device_display_mode_map_t modes { { "dummy", mode }, { "monitor", { mode.resolution, { 120, 1 } } } };
    display_restore_state_t saved { { cloned, cloned }, {}, modes, {} };
    filter_persisted_modes(saved.original_modes, cloned, true, is_dummy);
    bool data_modified = false;

    EXPECT_TRUE(restore_display_settings(saved, saved.topology, data_modified).success);
    EXPECT_TRUE(display_api.topology_writes.empty());
    ASSERT_EQ(display_api.mode_writes.size(), 2u);
    EXPECT_EQ(display_api.mode_writes.at("dummy").refresh_rate.numerator, 60u);
    EXPECT_EQ(display_api.mode_writes.at("monitor").refresh_rate.numerator, 120u);
  }

  TEST_F(DisplaySettingsRestore, DoesNotRestoreModeAcrossChangedCloneMembership) {
    display_api.current_topology = cloned;
    display_restore_state_t saved { { extended, extended }, {}, { { "dummy", mode }, { "monitor", mode } }, {} };
    bool data_modified = false;

    EXPECT_TRUE(restore_display_settings(saved, saved.topology, data_modified).success);

    EXPECT_TRUE(display_api.topology_writes.empty());
    EXPECT_TRUE(display_api.mode_writes.empty());
    EXPECT_TRUE(saved.original_modes.empty());
    EXPECT_TRUE(data_modified);
  }

  TEST_F(DisplaySettingsRestore, LeavesInactiveTargetUnchanged) {
    display_api.current_topology = monitor_only;
    display_restore_state_t saved { { dummy_only, dummy_only }, "dummy", { { "dummy", mode } }, { { "dummy", hdr_state_e::disabled } } };
    bool data_modified = false;

    EXPECT_TRUE(restore_display_settings(saved, saved.topology, data_modified).success);

    EXPECT_TRUE(display_api.topology_writes.empty());
    EXPECT_TRUE(display_api.mode_writes.empty());
    EXPECT_TRUE(display_api.hdr_writes.empty());
    EXPECT_TRUE(display_api.primary_writes.empty());
    EXPECT_TRUE(data_modified);
  }

  TEST_F(DisplaySettingsRestore, UnavailableActivePathsKeepSnapshotForRetry) {
    display_restore_state_t saved { { dummy_only, dummy_only }, {}, { { "dummy", mode } }, {} };
    bool data_modified = false;

    EXPECT_FALSE(restore_display_settings(saved, saved.topology, data_modified).success);

    EXPECT_TRUE(display_api.topology_writes.empty());
    EXPECT_TRUE(display_api.mode_writes.empty());
    EXPECT_TRUE(saved.original_modes.contains("dummy"));
    EXPECT_FALSE(data_modified);
  }

  TEST_F(DisplaySettingsRestore, RetriesOnlyTheSettingThatFailed) {
    display_api.current_topology = extended;
    display_api.modes_succeed = false;
    display_restore_state_t saved { { dummy_only, dummy_only }, {}, { { "dummy", mode } }, { { "dummy", hdr_state_e::disabled } } };
    bool data_modified = false;

    EXPECT_FALSE(restore_display_settings(saved, saved.topology, data_modified).success);

    EXPECT_TRUE(display_api.topology_writes.empty());
    EXPECT_TRUE(saved.original_modes.contains("dummy"));
    EXPECT_TRUE(saved.original_hdr_states.empty());
    EXPECT_TRUE(data_modified);

    display_api.modes_succeed = true;
    display_api.hdr_writes.clear();
    EXPECT_TRUE(restore_display_settings(saved, saved.topology, data_modified).success);

    EXPECT_TRUE(display_api.topology_writes.empty());
    EXPECT_TRUE(display_api.hdr_writes.empty());
    EXPECT_TRUE(saved.original_modes.empty());
  }

  TEST_F(DisplaySettingsRestore, StillRestoresAfterVirtualDisplayIsRemovedFromWorkingPaths) {
    const active_topology_t with_virtual_display { { "dummy" }, { "virtual" } };
    display_api.current_topology = extended;
    display_restore_state_t saved { { dummy_only, with_virtual_display }, "virtual", { { "dummy", mode } }, { { "dummy", hdr_state_e::enabled } } };
    const topology_pair_t after_virtual_display_removal { dummy_only, dummy_only };
    bool data_modified = false;

    EXPECT_TRUE(restore_display_settings(saved, after_virtual_display_removal, data_modified).success);

    EXPECT_EQ(display_api.topology_writes, (std::vector<active_topology_t> { dummy_only }));
    EXPECT_EQ(saved.topology.modified, with_virtual_display);
    EXPECT_TRUE(display_api.primary_writes.empty());
    EXPECT_TRUE(display_api.mode_writes.contains("dummy"));
    EXPECT_EQ(display_api.hdr_writes, (hdr_state_map_t { { "dummy", hdr_state_e::enabled } }));
    EXPECT_TRUE(saved.original_primary_display.empty());
    EXPECT_TRUE(data_modified);
  }

  TEST_F(DisplaySettingsRestore, RevertsTopologyThatTheSessionActuallyChanged) {
    display_api.current_topology = monitor_only;
    display_restore_state_t saved { { extended, dummy_only }, {}, { { "dummy", mode } }, {} };
    bool data_modified = false;

    const auto result = restore_display_settings(saved, saved.topology, data_modified);

    EXPECT_TRUE(result.success);
    EXPECT_EQ(display_api.topology_writes, (std::vector<active_topology_t> { dummy_only, extended }));
    EXPECT_EQ(result.active_topology, extended);
    EXPECT_TRUE(display_api.mode_writes.contains("dummy"));
    EXPECT_TRUE(data_modified);
  }

}  // namespace display_device
