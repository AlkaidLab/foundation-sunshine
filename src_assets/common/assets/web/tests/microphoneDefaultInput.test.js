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

test('a status poll started before a live test cannot dismiss its new failure', async (t) => {
  const harness = await startHarness()
  t.after(() => harness.close())
  const Audio = (await harness.load('/configs/tabs/Audio.vue')).default
  const healthy = { active_backend: 'usbip_experimental', online: true, error_code: '' }
  const lost = { active_backend: '', online: false, error_code: 'MIC_USBIP_TRANSPORT_LOST' }
  // Drive the pending poll, queued follow-up and manual refresh explicitly.
  t.mock.timers.enable({ apis: ['setInterval'] })
  const oldPoll = Promise.withResolvers()
  let polls = 0
  t.mock.method(globalThis, 'fetch', async (url) => {
    if (url === '/api/microphone/status') {
      polls++
      if (polls === 1) return oldPoll.promise
      return Response.json(polls === 2 ? lost : healthy)
    }
    if (url === '/api/microphone/test') return Response.json({ mode: 'live', success: false, error_code: lost.error_code })
    return Response.json({})
  })
  const page = await harness.mount({
    setup() {
      provide('cfgNav', { sub: ref('microphone'), title: ref('') })
      return () => h(Audio, { config: {}, platform: 'windows' })
    },
  }, {})
  t.after(() => page.unmount())
  assert.equal(polls, 1)
  await page.press(page.button('config.stream_mic_test'))
  assert.match(page.text(), /stream_mic_test_reconnecting/)
  oldPoll.resolve(Response.json(healthy))
  await page.settle()
  assert.equal(polls, 2)
  assert.match(page.text(), /stream_mic_test_reconnecting/)
  await page.press(page.button('config.microphone_redirect_refresh'))
  assert.doesNotMatch(page.text(), /stream_mic_test_reconnecting/)
})
