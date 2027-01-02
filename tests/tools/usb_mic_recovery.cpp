/**
 * @file tests/tools/usb_mic_recovery.cpp
 * @brief Exercise the stream's microphone redirect entry points without a driver or an audio API.
 */
#include "src/platform/windows/audio_default_guard.h"
#include "src/platform/windows/mic_write.h"
#include "src/platform/windows/usbip_device_transport.h"
#include "src/platform/windows/virtual_microphone_selftest.h"

#include <cstdlib>
#include <gtest/gtest.h>

boost::log::sources::severity_logger<int> verbose, debug, info, warning, error, fatal;
namespace config {
  audio_t audio {};
}
namespace telemetry {
  void
  driver_failed(std::string_view, std::string_view, std::string_view) {}
}  // namespace telemetry

namespace {
  bool lost = false;
  bool reject_attach = false;
  std::stop_source *cancel_during_attach = nullptr;
  int attaches = 0;
  int wasapi_starts = 0;
  virtual_usb::device *device = nullptr;

  void
  disconnect_usb() {
    ASSERT_NE(device, nullptr);
    lost = true;
    device->bus_reset();
  }
}  // namespace

namespace platf {
  struct usbip_device_transport::impl {};
  usbip_device_transport::usbip_device_transport(usbip_bus_address) {}
  usbip_device_transport::~usbip_device_transport() = default;
  bool
  usbip_device_transport::helper_present() { return true; }
  bool
  usbip_device_transport::available() const { return true; }
  bool
  usbip_device_transport::connection_lost() const noexcept { return lost; }
  usbip_transport_counters
  usbip_device_transport::counters() const { return {}; }

  bool
  usbip_device_transport::attach(virtual_usb::device &model, std::chrono::milliseconds) {
    ++attaches;
    if (cancel_during_attach) {
      cancel_during_attach->request_stop();
      EXPECT_TRUE(recovery_stop_.stop_requested());
      return false;
    }
    lost = false;
    device = &model;
    return !reject_attach;
  }

  void
  usbip_device_transport::detach() { device = nullptr; }

  virtual_usb::transport_status
  usbip_device_transport::status() const {
    using state = virtual_usb::transport_state;
    if (lost) return { state::failed, static_cast<int>(usbip_transport_error::connection_lost), {} };
    if (reject_attach) return { state::failed, static_cast<int>(usbip_transport_error::attach_failed), {} };
    return { state::attached, 0, {} };
  }

  namespace audio {
    std::optional<std::vector<default_endpoint>>
    capture_default_endpoints() { return std::nullopt; }
    // Keep the recovery harness independent of Windows default input selection.
    std::optional<std::set<std::wstring>>
    snapshot_capture_ids() { return std::nullopt; }
    std::wstring
    find_virtual_mic_endpoint(std::wstring_view, const std::optional<std::set<std::wstring>> &) { return {}; }
    bool
    switch_capture_defaults(const std::vector<default_endpoint> &, const std::wstring &, bool, std::set<ERole> *) { return false; }
    bool
    restore_default_endpoints(const std::vector<default_endpoint> &, std::initializer_list<std::wstring_view>,
      const std::set<std::wstring> *) { return false; }
    virtual_microphone_selftest_result
    run_virtual_microphone_selftest() {
      ADD_FAILURE() << "A live test must not play a tone";
      return {};
    }

    mic_write_wasapi_t::~mic_write_wasapi_t() = default;
    capture_e
    mic_write_wasapi_t::sample(std::vector<float> &) { std::abort(); }
    int
    mic_write_wasapi_t::init(std::wstring &, bool) {
      ++wasapi_starts;
      return 0;
    }
    int
    mic_write_wasapi_t::write_pcm(const std::int16_t *, std::size_t) { std::abort(); }
    int
    mic_write_wasapi_t::test_write() { std::abort(); }

    class UsbMicRecovery: public testing::Test {
    protected:
      std::wstring capture_id;

      void
      SetUp() override {
        config::audio.microphone_redirect_backend = "auto";
        attaches = wasapi_starts = 0;
        reject_attach = lost = false;
      }

      void
      TearDown() override {
        release_mic_redirect([] {});
      }
    };

    TEST_F(UsbMicRecovery, RebuildsOnlyUsbAfterRepeatedFailures) {
      ASSERT_EQ(init_mic_redirect(capture_id), 0);
      ASSERT_EQ(mic_redirect_status().active_backend, "usbip_experimental");
      const auto generation = mic_redirect_status().generation;
      std::int16_t pcm[960] {};
      EXPECT_EQ(write_mic_redirect_pcm(pcm, 960), 1920);
      EXPECT_FALSE(usbip_mic_needs_recovery());
      EXPECT_TRUE(test_mic_redirect().success);

      disconnect_usb();
      EXPECT_EQ(write_mic_redirect_pcm(pcm, 960), -2);
      EXPECT_TRUE(usbip_mic_needs_recovery());
      EXPECT_EQ(mic_redirect_status().state, "device_faulted");
      EXPECT_FALSE(mic_redirect_status().host_streaming);
      const auto fault = test_mic_redirect();
      EXPECT_FALSE(fault.success);
      EXPECT_EQ(fault.error_code, "MIC_USBIP_TRANSPORT_LOST");
      EXPECT_FALSE(recover_usbip_mic());  // teardown
      EXPECT_EQ(test_mic_redirect().error_code, "MIC_USBIP_TRANSPORT_LOST");

      reject_attach = true;
      for (int i = 0; i < 2; ++i) {
        EXPECT_FALSE(recover_usbip_mic());
        EXPECT_TRUE(usbip_mic_needs_recovery());
        EXPECT_FALSE(try_begin_mic_redirect_test());
        const auto failed = test_mic_redirect();
        EXPECT_EQ(failed.mode, "live");
        EXPECT_FALSE(failed.success);
        EXPECT_EQ(failed.error_code, "MIC_USBIP_CREATE_FAILED");
      }
      reject_attach = false;
      ASSERT_TRUE(recover_usbip_mic());
      EXPECT_FALSE(usbip_mic_needs_recovery());
      EXPECT_GT(mic_redirect_status().generation, generation);
      EXPECT_TRUE(mic_redirect_status().fallback_reason.empty());
      EXPECT_TRUE(test_mic_redirect().success);
      EXPECT_EQ(write_mic_redirect_pcm(pcm, 960), 1920);
      EXPECT_EQ(wasapi_starts, 0);
      EXPECT_EQ(attaches, 4);
    }

    TEST_F(UsbMicRecovery, DetectsSilentLossAndStopsRetryingOnRelease) {
      config::audio.microphone_redirect_backend = "usbip_experimental";
      ASSERT_EQ(init_mic_redirect(capture_id), 0);
      EXPECT_FALSE(usbip_mic_needs_recovery());
      disconnect_usb();
      ASSERT_TRUE(usbip_mic_needs_recovery());
      EXPECT_FALSE(recover_usbip_mic());
      ASSERT_TRUE(recover_usbip_mic());
      EXPECT_TRUE(test_mic_redirect().success);
      disconnect_usb();
      EXPECT_FALSE(recover_usbip_mic());
      release_mic_redirect([] {});
      EXPECT_FALSE(usbip_mic_needs_recovery());
      EXPECT_EQ(attaches, 2);
      EXPECT_TRUE(try_begin_mic_redirect_test());
      end_mic_redirect_test();
    }

    TEST_F(UsbMicRecovery, CancelledRecoveryDoesNotAttachOrFallBack) {
      ASSERT_EQ(init_mic_redirect(capture_id), 0);
      disconnect_usb();
      std::stop_source group;
      EXPECT_FALSE(recover_usbip_mic(group.get_token()));
      group.request_stop();
      EXPECT_FALSE(recover_usbip_mic(group.get_token()));
      EXPECT_EQ(attaches, 1);
      EXPECT_EQ(wasapi_starts, 0);
      // A new group may retry, even if it arrived before the next mix tick.
      std::stop_source next;
      EXPECT_TRUE(recover_usbip_mic(next.get_token()));
      EXPECT_EQ(attaches, 2);
    }

    TEST_F(UsbMicRecovery, LastUserLeavingDuringFirstAttachDoesNotStartCable) {
      std::stop_source group;
      cancel_during_attach = &group;
      EXPECT_EQ(init_mic_redirect(capture_id, group.get_token()), -1);
      cancel_during_attach = nullptr;
      EXPECT_EQ(attaches, 1);
      EXPECT_EQ(wasapi_starts, 0);
      EXPECT_EQ(init_mic_redirect(capture_id, group.get_token()), -1);
      EXPECT_EQ(attaches, 1);
      EXPECT_EQ(init_mic_redirect(capture_id), 0);
    }

    TEST_F(UsbMicRecovery, InitialAutoFallbackStillReportsALiveCable) {
      reject_attach = true;
      ASSERT_EQ(init_mic_redirect(capture_id), 0);
      EXPECT_EQ(mic_redirect_status().active_backend, "vb_cable");
      EXPECT_TRUE(test_mic_redirect().success);
      EXPECT_FALSE(usbip_mic_needs_recovery());
      EXPECT_EQ(wasapi_starts, 1);
    }
  }  // namespace audio
}  // namespace platf
