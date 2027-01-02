import test from 'node:test'
import assert from 'node:assert/strict'
import fs from 'node:fs'
import { setImmediate } from 'node:timers/promises'
import { createRenderer } from 'vue'
import { useHdrRuntime } from '../composables/useHdrRuntime.js'

const read = (path) => fs.readFileSync(new URL(path, import.meta.url), 'utf8')

// The overview is drawn once: it starts from what the last visit kept and says (ctx.pending) when it cannot be drawn yet, so the tiles are not laid out from nothing and then again when the host answers.
test('the overview tells the dashboard when it cannot be drawn yet (ctx.pending) and starts from the data it kept', () => {
  const source = read('../views/Home.vue')
  assert.match(source, /const dashCtx = computed\(\(\) => \(\{ pending: pending\.value,/)
  assert.match(source, /useHostLive\(\{[^}]*keep: true/)
  assert.match(source, /hostData\.peek\('config'\)/)
  assert.match(source, /hostData\.peek\('apps'\)/)
  assert.match(source, /SETTLE_CAP_MS/)
})

test('the page does not wait for an external reading: the version check is not one of the reads the first frame needs', () => {
  const source = read('../views/Home.vue')
  const reads = /const reads = reactive\(\{([^}]*)\}\)/.exec(source)?.[1] || ''
  assert.deepEqual([...reads.matchAll(/(\w+):/g)].map((m) => m[1]).sort(), ['apps', 'config', 'logs', 'pad'])
})

test('a page that asks to keep starts from the last answers of the host and keeps its own; one that does not is unchanged', async (t) => {
  t.mock.timers.enable({ apis: ['setTimeout', 'setInterval'] })
  const { useHostLive } = await import('../composables/useHostLive.js')
  Object.defineProperty(globalThis, 'document', { value: { hidden: true, addEventListener() {}, removeEventListener() {} }, configurable: true })
  Object.defineProperty(globalThis, 'window', { value: { addEventListener() {}, removeEventListener() {} }, configurable: true })
  const options = { want: () => new Set(), platform: () => 'windows' }
  const first = useHostLive({ ...options, keep: true })
  assert.equal(first.local.value, null)
  first.sessions.value = [{ client_name: 'Phone' }]
  first.local.value = true
  const second = useHostLive({ ...options, keep: true })
  assert.deepEqual(second.sessions.value, [{ client_name: 'Phone' }])
  assert.equal(second.local.value, true)
  const plain = useHostLive(options)
  assert.deepEqual(plain.sessions.value, [])
  assert.equal(plain.local.value, null)
})

test('sessions keep polling remotely and recover localhost diagnostics after authentication errors', async (t) => {
  t.mock.timers.enable({ apis: ['setTimeout', 'setInterval'] })
  const { useHostLive } = await import('../composables/useHostLive.js')
  const fakeDocument = Object.assign(new EventTarget(), { hidden: false })
  Object.defineProperty(globalThis, 'document', { value: fakeDocument, configurable: true })
  Object.defineProperty(globalThis, 'window', { value: new EventTarget(), configurable: true })

  let sessionResponse = { local_runtime_allowed: false, sessions: [{ session_id: 1 }] }
  let sessionStatus = 200
  const calls = []
  t.mock.method(globalThis, 'fetch', async (path) => {
    calls.push(path)
    if (path === '/api/runtime/sessions') return Response.json(sessionResponse, { status: sessionStatus })
    if (path === '/api/runtime/hdr') return Response.json({ available: true, pipelines: [{ hdr_mode: 'hdr10' }] })
    if (path === '/api/perf/current') return Response.json({ sessions: [{ active: true, session_id: sessionResponse.sessions[0].session_id }] })
    return Response.json({ supported: true })
  })

  const renderer = createRenderer({ createComment: () => ({}), insert() {}, remove() {} })
  let live, hdr
  const app = renderer.createApp({
    setup() {
      live = useHostLive({ want: () => new Set(['session', 'hdr', 'cpu']), platform: () => 'windows' })
      hdr = useHdrRuntime({ enabled: () => live.local.value === true, config: { hevc_mode: 3 } })
      return () => null
    },
  })
  app.mount({})
  t.after(() => app.unmount())

  const advance = async (ms) => {
    t.mock.timers.tick(ms)
    await setImmediate()
  }
  const sessionsPath = '/api/runtime/sessions'
  await advance(1)
  assert.equal(live.local.value, false)
  assert.equal(live.sessions.value[0].session_id, 1)
  assert.deepEqual(calls, [sessionsPath])

  sessionResponse = { local_runtime_allowed: false, sessions: [{ session_id: 2 }] }
  await advance(1000)
  await live.refreshAux()
  assert.equal(live.local.value, false)
  assert.equal(live.sessions.value[0].session_id, 2)
  assert.deepEqual(calls, [sessionsPath, sessionsPath])

  sessionResponse.local_runtime_allowed = true
  await advance(1000)
  await advance(1)
  assert.equal(live.local.value, true)
  assert.equal(hdr.view.value.state, 'running')
  assert.deepEqual(calls.slice(2).sort(), [
    '/api/perf/current', '/api/perf/frame-rates', '/api/runtime/hdr',
    '/api/runtime/hdr-calibration', sessionsPath, '/api/runtime/system',
  ].sort())

  calls.length = 0
  sessionStatus = 401
  await advance(1000)
  assert.equal(live.local.value, false)
  assert.deepEqual(live.sessions.value, [])
  assert.equal(live.perf.value, null)
  assert.equal(live.hdr.value, null)
  assert.equal(live.system.value, null)
  assert.equal(hdr.status.value, null)
  await live.refreshAux()
  await advance(1999)
  assert.deepEqual(calls, [sessionsPath])

  sessionStatus = 403
  await advance(1)
  assert.deepEqual(calls, [sessionsPath, sessionsPath])
  assert.equal(live.local.value, false)
  assert.deepEqual(live.sessions.value, [])

  calls.length = 0
  sessionStatus = 200
  sessionResponse.sessions = [{ session_id: 3 }]
  await advance(2000)
  await advance(1)
  assert.equal(live.local.value, true)
  assert.equal(live.perf.value.sessionId, 3)
  assert.equal(live.hdr.value.supported, true)
  assert.equal(live.system.value.supported, true)
  assert.equal(hdr.view.value.state, 'running')
  assert.deepEqual(calls.sort(), [
    '/api/perf/current', '/api/perf/frame-rates', '/api/runtime/hdr',
    '/api/runtime/hdr-calibration', sessionsPath, '/api/runtime/system',
  ].sort())

  sessionResponse.local_runtime_allowed = false
  calls.length = 0
  await advance(1000)
  await advance(3000)
  await live.refreshAux()
  assert.deepEqual(calls, [sessionsPath, sessionsPath])
  assert.equal(hdr.status.value, null)
  assert.equal(live.system.value, null)
})

test('diagnostic responses from before reauthentication cannot affect the recovered polls', async (t) => {
  t.mock.timers.enable({ apis: ['setTimeout', 'setInterval'] })
  const { useHostLive } = await import('../composables/useHostLive.js')
  Object.defineProperty(globalThis, 'document', { value: Object.assign(new EventTarget(), { hidden: false }), configurable: true })
  Object.defineProperty(globalThis, 'window', { value: new EventTarget(), configurable: true })

  const firstSystem = Promise.withResolvers()
  const firstCalibration = Promise.withResolvers()
  let sessionStatus = 200
  let systemCalls = 0
  let calibrationCalls = 0
  t.mock.method(globalThis, 'fetch', async (path) => {
    if (path === '/api/runtime/sessions') return Response.json({ local_runtime_allowed: true }, { status: sessionStatus })
    if (path === '/api/runtime/hdr-calibration') {
      calibrationCalls += 1
      return calibrationCalls === 1 ? firstCalibration.promise : Response.json({ supported: true })
    }
    assert.equal(path, '/api/runtime/system')
    systemCalls += 1
    return systemCalls === 1 ? firstSystem.promise : Response.json({ supported: true })
  })

  const renderer = createRenderer({ createComment: () => ({}), insert() {}, remove() {} })
  let live
  const app = renderer.createApp({
    setup() {
      live = useHostLive({ want: () => new Set(['cpu', 'hdr']), platform: () => 'windows' })
      return () => null
    },
  })
  app.mount({})
  t.after(() => app.unmount())

  const advance = async (ms) => {
    t.mock.timers.tick(ms)
    await setImmediate()
  }
  await advance(1)
  await advance(1)
  assert.equal(systemCalls, 1)
  assert.equal(calibrationCalls, 1)

  sessionStatus = 401
  await advance(2000)
  assert.equal(live.local.value, false)
  sessionStatus = 200
  await advance(2000)
  assert.equal(live.local.value, true)
  assert.equal(live.hdr.value?.supported, true)

  firstSystem.resolve(new Response(null, { status: 401 }))
  firstCalibration.resolve(new Response(null, { status: 401 }))
  await setImmediate()
  assert.equal(live.hdr.value?.supported, true)
  await advance(3000)
  assert.equal(systemCalls, 2)
  assert.equal(live.system.value?.supported, true)
})
