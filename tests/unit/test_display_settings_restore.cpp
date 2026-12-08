#include <algorithm>

#include <gtest/gtest.h>

#include "src/logging_severity.h"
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

    TEST(PrivacyResume, ArtworkReactivatesOnlyConnectedOutputsFromTheSavedLayout) {
      display_restore_state_t state {};
      state.topology.initial = { { "panel", "unplugged" } };
      device_info_map_t connected {};
      connected["panel"].device_state = device_state_e::inactive;
      connected["disabled"].device_state = device_state_e::inactive;
      connected["active"].device_state = device_state_e::active;
      const auto desired = state.artwork_devices(connected);
      EXPECT_EQ(desired.at("panel").device_state, device_state_e::active);
      EXPECT_EQ(desired.at("disabled").device_state, device_state_e::inactive);
      EXPECT_EQ(desired.at("active").device_state, device_state_e::active);
      EXPECT_FALSE(desired.contains("unplugged"));
      EXPECT_TRUE(state.artwork_devices({}).empty());
    }

    TEST(PrivacyResume, RebuiltVirtualDisplayRetainsSavedPrimary) {
      display_restore_state_t state {};
      state.topology.initial = { { "old" }, { "panel" } };
      state.topology.modified = { { "old" } };
      state.privacy_primary = "old";
      state.original_primary_display = "panel";
      state.replace_vdd_id("old", "new");
      EXPECT_EQ(state.topology.initial.front().front(), "new");
      EXPECT_EQ(state.topology.modified.front().front(), "new");
      EXPECT_EQ(state.privacy_primary, "new");
      EXPECT_EQ(state.original_primary_display, "panel");
    }

    struct display_api_mock_t {
      active_topology_t current_topology;
      std::vector<active_topology_t> topology_writes;
      device_display_mode_map_t mode_writes;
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
