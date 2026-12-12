import assert from 'node:assert/strict'
import test from 'node:test'
import { createRenderer } from 'vue'
import { useRuntimeSessions } from '../composables/useRuntimeSessions.js'

test('runtime polls pause in a covered frame, coalesce and stop after unmount', async (t) => {
  const original = globalThis.document
  const doc = globalThis.document = new EventTarget()
  t.after(() => { globalThis.document = original })
  doc.hidden = true
  const first = Promise.withResolvers()
  let reads = 0
  t.mock.method(globalThis, 'fetch', async () => {
    reads++
    if (reads === 1) await first.promise
    return Response.json({ sessions: [{ app_name: 'Desktop' }] })
  })
  t.mock.timers.enable({ apis: ['setTimeout'] })
  const renderer = createRenderer({
    createComment: () => ({}), insert() {}, remove() {}, parentNode: () => null, nextSibling: () => null,
  })
  let runtime
  const app = renderer.createApp({ setup() { runtime = useRuntimeSessions(); return () => null } })
  app.mount({})
  t.mock.timers.tick(5000)
  assert.equal(reads, 0)
  doc.hidden = false
  doc.dispatchEvent(new Event('visibilitychange'))
  void runtime.refresh()
  assert.equal(reads, 1)
  first.resolve()
  await new Promise(setImmediate)
  assert.equal(runtime.sessions.value[0].app_name, 'Desktop')
  t.mock.timers.tick(1)
  assert.equal(reads, 2, 'refresh after closing an app is not lost behind a pending poll')
  app.unmount()
  await new Promise(setImmediate)
  doc.dispatchEvent(new Event('visibilitychange'))
  t.mock.timers.tick(10000)
  assert.equal(reads, 2)
})
