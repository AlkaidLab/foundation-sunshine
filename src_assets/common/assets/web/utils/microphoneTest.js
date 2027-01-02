// SPDX-License-Identifier: GPL-3.0-only
// A live check only reads route status. It never attempts to play a tone.
export function microphoneTestMessage({ success, mode, backend, error_code: code }) {
  const usb = backend === 'usbip_experimental'
  if (success === true) {
    if (mode === 'live') return 'config.stream_mic_test_success_live'
    return usb ? 'config.stream_mic_test_success_usbip' : 'config.stream_mic_test_success'
  }
  if (code === 'MIC_TEST_BUSY' || code === 'MIC_USBIP_DEVICE_BUSY') return 'config.stream_mic_test_busy'
  if (code === 'MIC_USBIP_START_TIMEOUT') return 'config.stream_mic_test_timeout'
  if (mode === 'live') {
    return code === 'MIC_USBIP_TRANSPORT_LOST' ? 'config.stream_mic_test_reconnecting' : 'config.stream_mic_test_live_failed'
  }
  if (code === 'MIC_USBIP_COMPONENT_UNAVAILABLE' || code === 'MIC_USBIP_CREATE_FAILED' ||
      code === 'MIC_USBIP_TRANSPORT_LOST' || (usb && code === 'MIC_TEST_DEVICE_UNAVAILABLE')) {
    return 'config.stream_mic_test_usbip_unavailable'
  }
  if (code === 'MIC_TEST_DEVICE_UNAVAILABLE') return 'config.stream_mic_test_device_unavailable'
  if (code === 'MIC_BACKEND_DISABLED') return 'config.microphone_redirect_backend_disabled'
  return 'config.stream_mic_test_failed'
}
