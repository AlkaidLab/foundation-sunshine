import assert from 'node:assert/strict'
import test from 'node:test'
import { startHarness } from './helpers/editorHarness.js'
import { findAll, isDisabled } from './helpers/fakeDom.js'
import { h, provide, reactive, ref } from 'vue'

test('the default USB input remains reachable when the selected backend cannot use it', async (t) => {
  const harness = await startHarness()
  t.after(() => harness.close())
  const Audio = (await harness.load('/configs/tabs/Audio.vue')).default
  const config = reactive({ microphone_redirect_backend: 'vb_cable', usb_mic_default_input: true })
  const page = await harness.mount({
    setup() {
      provide('cfgNav', { sub: ref('microphone'), title: ref('') })
      return () => h(Audio, { config, platform: 'windows' })
    },
  }, {})
  t.after(() => page.unmount())
  for (const backend of ['vb_cable', 'disabled', 'auto', 'usbip_experimental']) {
    config.microphone_redirect_backend = backend
    await harness.settle(2)
    const rows = findAll(page.root, (node) => node.attrs['data-cfg'] === 'usb_mic_default_input')
    assert.equal(rows.length, 1, backend)
    const toggle = page.switches('config.usb_mic_default_input')[0]
    assert.ok(toggle, backend)
    const disabled = backend === 'vb_cable' || backend === 'disabled'
    assert.equal(isDisabled(toggle), disabled, backend)
    assert.equal(page.text().includes('config.usb_mic_default_input_requires_usbip'), disabled)
    assert.equal(config.usb_mic_default_input, true)
  }
})
