import test from 'node:test'
import assert from 'node:assert/strict'
import { startHarness } from './helpers/editorHarness.js'
import { findAll } from './helpers/fakeDom.js'
import { defineComponent, h, ref } from 'vue'
import { usePin } from '../composables/usePin.js'

test('setup navigation waits for the pairing sheet history entry and dialog to close', async t => {
  const harness = await startHarness()
  const original = globalThis.history
  const listeners = new Set()
  const events = []
  let page
  t.after(async () => {
    page?.unmount()
    globalThis.history = original
    await harness.close()
  })
  t.mock.method(globalThis.window, 'addEventListener', (type, fn) => {
    if (type === 'popstate') listeners.add(fn)
  })
  t.mock.method(globalThis.window, 'removeEventListener', (type, fn) => {
    if (type === 'popstate') listeners.delete(fn)
  })
  const history = {
    state: {},
    pushState(state) { this.state = state },
    back() { events.push('back') },
  }
  globalThis.history = history
  const { default: PairingSheet } = await harness.load('/components/PairingSheet.vue')
  const sheet = ref(null)
  const pin = usePin()
  pin.remoteConnectLoaded.value = true
  pin.remoteConnect.value.canApproveEnrollment = true
  page = await harness.mount(defineComponent({
    setup: () => () => h(PairingSheet, {
      ref: sheet, pin, guided: true,
      onSetup(step) {
        assert.equal(findAll(page.root, node => node.tagName === 'dialog' && node.open).length, 0)
        events.push(step)
      },
    }),
  }), {})
  sheet.value.openPairing('remote')
  await page.settle()
  assert.equal(history.state.sheetOpen, true)
  await page.press(page.button('connections.remote_custom_add_nodes'))
  assert.deepEqual(events, ['back'])
  history.state = {}
  for (const listener of listeners) listener({ state: history.state })
  await page.settle()
  assert.deepEqual(events, ['back', 1])
})
