import test from 'node:test'
import assert from 'node:assert/strict'
import { startHarness } from './helpers/editorHarness.js'
import { effectScope, nextTick, ref } from 'vue'

test('a new PIN request preserves the active entry, but a lost target requires selection even after an empty poll', async t => {
  const harness = await startHarness()
  const scope = effectScope()
  t.after(async () => { scope.stop(); await harness.close() })
  const { usePendingPin } = await harness.load('/composables/usePendingPin.js')
  let answer
  let generation = 0
  t.mock.method(globalThis, 'fetch', () => new Promise(resolve => { answer = resolve }))
  const poll = async ids => {
    const requests = ids.map(id => ({ id, invite_id: id === 'A' ? 'invite-a' : undefined, device_name: 'Phone', expires_at: Math.floor(Date.now() / 1000) + 300 }))
    answer({ ok: true, json: async () => ({ requests, generation: ++generation }) })
    await new Promise(resolve => setImmediate(resolve))
    await nextTick()
  }
  const pin = ref(''), name = ref('')
  const flow = scope.run(() => usePendingPin(ref(true), ref(''), pin, name))
  await poll(['A'])
  assert.equal(flow.selected.value.id, 'A')
  assert.equal(flow.selected.value.inviteId, 'invite-a')
  pin.value = '12'
  name.value = 'My phone'
  await poll(['B', 'A'])
  assert.equal(flow.selected.value.id, 'A')
  assert.equal(pin.value, '12')
  assert.equal(name.value, 'My phone')
  flow.choose(flow.requests.value[0])
  assert.equal(flow.selected.value.id, 'B')
  assert.equal(flow.selected.value.inviteId, undefined)
  assert.equal(pin.value, '')
  pin.value = '34'
  await poll(['A'])
  assert.equal(flow.selected.value, undefined)
  assert.equal(pin.value, '')
  assert.equal(name.value, '')
  await poll([])
  await poll(['C'])
  assert.equal(flow.selected.value, undefined)
  flow.choose(flow.requests.value[0])
  assert.equal(flow.selected.value.id, 'C')
})
