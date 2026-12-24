#include <gtest/gtest.h>

#include <string>
#include <utility>
#include <vector>

#include "src/platform/windows/display_device/settings_hdr.h"

namespace display_device {
  namespace {

    topology_metadata_t
    metadata_for(std::string device_id, std::vector<std::string> duplicated_devices, bool primary_requested = false) {
      return topology_metadata_t {
        { { device_id } },
        {},
        primary_requested,
        std::move(duplicated_devices),
      };
    }

    TEST(DisplayHdrChange, HdrOnlyDifferenceIsDetectedForTheRequestedDisplay) {
      const auto metadata = metadata_for("A", { "A" });
      const hdr_state_map_t current { { "A", hdr_state_e::enabled }, { "B", hdr_state_e::disabled } };
      const auto target = determine_new_hdr_states(false, current, metadata);
      EXPECT_NE(target, current);
      EXPECT_EQ(changed_hdr_states(current, target), (hdr_state_map_t { { "A", hdr_state_e::disabled } }));
    }

    TEST(DisplayHdrChange, AlreadyMatchingHdrIsNotCommitted) {
      const auto metadata = metadata_for("A", { "A" });
      const hdr_state_map_t current { { "A", hdr_state_e::disabled }, { "B", hdr_state_e::disabled } };
      const auto target = determine_new_hdr_states(false, current, metadata);
      EXPECT_EQ(target, current);
      EXPECT_TRUE(changed_hdr_states(current, target).empty());
    }

    TEST(DisplayHdrChange, PrimaryRequestChangesEveryDisplayInTheCloneGroup) {
      const auto metadata = metadata_for("A", { "A", "B" }, true);
      const hdr_state_map_t current { { "A", hdr_state_e::enabled }, { "B", hdr_state_e::enabled } };
      const auto target = determine_new_hdr_states(false, current, metadata);
      EXPECT_EQ(changed_hdr_states(current, target), (hdr_state_map_t {
                                                       { "A", hdr_state_e::disabled },
                                                       { "B", hdr_state_e::disabled },
                                                     }));
    }

    TEST(DisplayHdrChange, UnknownHdrStateIsNeverWritten) {
      const auto metadata = metadata_for("A", { "A" });
      const hdr_state_map_t current { { "A", hdr_state_e::unknown } };
      const auto target = determine_new_hdr_states(false, current, metadata);
      EXPECT_EQ(target, current);
      EXPECT_TRUE(changed_hdr_states(current, target).empty());
    }

    TEST(DisplayHdrChange, UnsupportedHdrDisplayGetsNoTargetState) {
      // Checked reads omit displays without HDR support instead of reporting
      // `unknown`; that must not turn into an `unknown` target or a commit.
      const auto metadata = metadata_for("A", { "A" });
      const hdr_state_map_t current {};
      const auto target = determine_new_hdr_states(false, current, metadata);
      EXPECT_EQ(target, current);
      EXPECT_TRUE(changed_hdr_states(current, target).empty());
    }

    TEST(DisplayHdrChange, UnsupportedCloneMemberDoesNotBlockSupportedOne) {
      const auto metadata = metadata_for("A", { "A", "B" }, true);
      const hdr_state_map_t current { { "B", hdr_state_e::enabled } };
      const auto target = determine_new_hdr_states(false, current, metadata);
      EXPECT_EQ(target, (hdr_state_map_t { { "B", hdr_state_e::disabled } }));
      EXPECT_EQ(changed_hdr_states(current, target), (hdr_state_map_t { { "B", hdr_state_e::disabled } }));
    }

    TEST(DisplayHdrChange, FreshVddMatchingStateStillNeedsACommit) {
      const auto metadata = metadata_for("VDD", { "VDD" });
      const hdr_state_map_t current { { "VDD", hdr_state_e::enabled } };
      const auto target = determine_new_hdr_states(true, current, metadata);
      EXPECT_EQ(target, current);
      EXPECT_EQ(changed_hdr_states(current, target, "VDD"), (hdr_state_map_t { { "VDD", hdr_state_e::enabled } }));
    }

  }  // namespace
}  // namespace display_device