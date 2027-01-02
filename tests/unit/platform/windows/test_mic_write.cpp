/**
 * @file tests/unit/platform/windows/test_mic_write.cpp
 * @brief A missing cable must not turn a working playback device into a microphone sink.
 */
#ifdef _WIN32

  #include "src/audio_devices.h"
  #include "src/platform/windows/mic_write.h"

  #include <gtest/gtest.h>

TEST(MicWrite, RejectsDefaultPlaybackWithoutVbCable) {
  const auto hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  ASSERT_TRUE(SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE);
  auto uninit = util::fail_guard([&] {
    if (SUCCEEDED(hr)) CoUninitialize();
  });

  std::vector<audio_devices::endpoint_t> endpoints;
  if (!audio_devices::enumerate_endpoints(endpoints)) {
    GTEST_SKIP() << "MMDevice enumeration unavailable";
  }
  bool has_default_render = false;
  for (const auto &endpoint : endpoints) {
    if (endpoint.state != "active") continue;
    if (audio_devices::is_vb_cable(endpoint)) {
      GTEST_SKIP() << "Requires a host without active VB-CABLE endpoints";
    }
    if (endpoint.flow == audio_devices::flow_e::render && endpoint.is_default) {
      has_default_render = true;
    }
  }
  if (!has_default_render) {
    GTEST_SKIP() << "No default playback device to guard against";
  }

  // Exercise the live path too. Never submit samples, even if the regression returns.
  platf::audio::mic_write_wasapi_t live;
  std::wstring capture_id;
  EXPECT_EQ(live.init(capture_id), -1);
  platf::audio::mic_write_wasapi_t test;
  EXPECT_EQ(test.init(capture_id, true), -1);
}

#endif
