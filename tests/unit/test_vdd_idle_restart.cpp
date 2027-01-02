#ifdef _WIN32

#include "src/display_device/bounded_call.h"
#include "src/display_device/vdd_utils.h"
#include "src/display_device/vdd_idle_restart.h"

#include <future>
#include <gtest/gtest.h>

namespace {
  using namespace std::chrono_literals;
  using display_device::vdd_ioctl::detail::restart_gate;

  TEST(VddIdleRestart, RejectsMalformedOrExpiringReservations) {
    using display_device::vdd_ioctl::detail::usable_grant;

    VDD_IDLE_RESTART grant { sizeof(VDD_IDLE_RESTART), VDD_IDLE_RESTART_VERSION, 64, 192, 6000 };
    EXPECT_TRUE(usable_grant(grant, sizeof(grant), 1000));
    EXPECT_FALSE(usable_grant(grant, sizeof(grant) - 1, 1000));
    EXPECT_FALSE(usable_grant(grant, sizeof(grant), 5000));
    EXPECT_FALSE(usable_grant(grant, sizeof(grant), 6001));
    grant.HandleGrowth = 0;
    EXPECT_FALSE(usable_grant(grant, sizeof(grant), 1000));
    grant.HandleGrowth = 192;
    ++grant.Version;
    EXPECT_FALSE(usable_grant(grant, sizeof(grant), 1000));
  }

  TEST(VddIdleRestart, SkippedMaintenanceReleasesTheSlot) {
    restart_gate gate;
    EXPECT_TRUE(gate.wait_for(0ms));
    {
      auto slot = gate.try_begin();
      ASSERT_TRUE(slot);
      EXPECT_FALSE(gate.try_begin());
      EXPECT_FALSE(gate.wait_for(0ms));
    }
    EXPECT_TRUE(gate.wait_for(0ms));
    EXPECT_TRUE(gate.try_begin());
  }

  TEST(VddIdleRestart, SlowWorkerStillExcludesAnotherRestartAfterTeardownReturns) {
    auto gate = std::make_shared<restart_gate>();
    std::promise<void> release;
    const auto resumed = release.get_future().share();
    auto slot = gate->try_begin();
    ASSERT_TRUE(slot);
    EXPECT_FALSE(display_device::run_bounded([gate, slot = std::move(slot), resumed] {
      resumed.wait();
    }, 20ms));
    EXPECT_FALSE(gate->try_begin());
    EXPECT_FALSE(gate->wait_for(20ms));
    release.set_value();
    EXPECT_TRUE(gate->wait_for(2s));
    EXPECT_TRUE(gate->try_begin());
  }

  TEST(VddIdleRestart, RetainsLastActiveScreenWhenThereIsNoLayoutToRestore) {
    using namespace display_device;
    device_info_map_t devices;
    EXPECT_TRUE(vdd_utils::keep_headless_monitor(devices, "vdd", false));
    devices["vdd"].device_state = device_state_e::primary;
    EXPECT_TRUE(vdd_utils::keep_headless_monitor(devices, "vdd", true));
    EXPECT_TRUE(vdd_utils::keep_headless_monitor(devices, "vdd", false));
    devices["physical"].device_state = device_state_e::inactive;
    EXPECT_TRUE(vdd_utils::keep_headless_monitor(devices, "vdd", false));
    EXPECT_FALSE(vdd_utils::keep_headless_monitor(devices, "vdd", true));
    devices["physical"].device_state = device_state_e::active;
    EXPECT_FALSE(vdd_utils::keep_headless_monitor(devices, "vdd", false));
    EXPECT_FALSE(vdd_utils::keep_headless_monitor(devices, "missing", false));
  }
}  // namespace

#endif
