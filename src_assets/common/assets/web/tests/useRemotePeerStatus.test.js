import assert from 'node:assert/strict'
import test from 'node:test'
import { createRenderer, nextTick } from 'vue'
import { usePin } from '../composables/usePin.js'
import { useRemotePeerDraft } from '../composables/useRemotePeerDraft.js'
import { useRemotePeerStatus } from '../composables/useRemotePeerStatus.js'

const first = 'udp://one.example:11010'
const second = 'tcp://two.example:443'
const third = 'udp://three.example:11010'
const reply = (...peers) => Response.json({ status: true, known: true, peers })
const flush = () => new Promise(setImmediate)

async function openPage(t, { hidden = false, enabled = true, read } = {}) {
  const original = globalThis.document
  const doc = globalThis.document = new EventTarget()
  doc.hidden = hidden
  const host = {
    enabled, running: enabled, runtimeStateKnown: true, applyPending: false,
    customPeers: [first], savedPeers: [first, second, third],
  }
  const requests = []
  const api = { read: read ?? (() => reply({ peer: first, state: 'connected' })), lists: 0 }
  t.mock.timers.enable({ apis: ['setTimeout'] })
  t.mock.method(globalThis, 'fetch', async (url, options) => {
    if (url === '/api/clients/list') {
      api.lists++
      return Response.json({ status: true, named_certs: [], remoteConnect: host })
    }
    if (url === '/api/remote-connect/enabled') {
      host.enabled = host.running = JSON.parse(options.body).enabled
      return Response.json({ status: true, saved: true, ...host })
    }
    if (url === '/api/remote-connect/custom-peer') {
      const { peers, boundPeers } = JSON.parse(options.body)
      host.customPeers = boundPeers
      host.savedPeers = peers
      return Response.json({ status: true, saved: true, ...host, peers, boundPeers })
    }
    requests.push({ url, ...options })
    return api.read(options)
  })
  const renderer = createRenderer({ createComment: () => ({}), insert() {}, remove() {} })
  let page
  const app = renderer.createApp({
    setup() {
      const pin = usePin()
      const draft = useRemotePeerDraft(pin, (key) => key, () => {})
      page = { pin, draft, ...useRemotePeerStatus(pin, draft.boundPeersDraft) }
      return () => null
    },
  })
  app.mount({})
  let closed = false
  const close = () => {
    if (!closed) {
      app.unmount()
      closed = true
    }
  }
  t.after(() => {
    close()
    globalThis.document = original
  })
  const setHidden = async (value) => {
    doc.hidden = value
    doc.dispatchEvent(new Event('visibilitychange'))
    await flush()
  }
  const tick = async (ms) => {
    t.mock.timers.tick(ms)
    await flush()
  }
  await flush()
  return { ...page, api, host, requests, close, setHidden, tick }
}

test('reads once per visible refresh, never from the pairing page or an unavailable runtime', async (t) => {
  const { api, host, requests, pin, peerStatuses, setHidden, tick } = await openPage(t, { hidden: true })
  assert.equal(requests.length, 0)
  await setHidden(false)
  assert.equal(api.lists, 1)
  assert.equal(requests.length, 1)
  assert.equal(requests[0].url, '/api/remote-connect/peers')
  assert.equal(requests[0].method ?? 'GET', 'GET')
  assert.equal(requests[0].cache, 'no-store')
  assert.equal(peerStatuses.value.get(first).key, 'connections.remote_peer_connected')
  await tick(30000)
  await usePin().refreshClients()
  assert.equal(requests.length, 1)
  await pin.refreshClients()
  await flush()
  assert.equal(requests.length, 2)
  for (const [field, value] of [['enabled', false], ['running', false], ['runtimeStateKnown', false], ['applyPending', true], ['customPeers', []]]) {
    const original = host[field]
    host[field] = value
    await pin.refreshClients()
    await tick(5000)
    assert.equal(requests.length, 2, field)
    assert.equal(peerStatuses.value.size, 0)
    host[field] = original
  }
})

test('only applied bindings display results and share a warning, even when the draft changes', async (t) => {
  const { api, host, pin, requests, draft, peerStatuses, peerFailure, peerFailureKey, tick } = await openPage(t)
  host.customPeers = [first, second]
  api.read = () => reply(
    { peer: second, state: 'disconnected', error: 'handshake_closed' },
    { peer: first, state: 'connecting', error: 'timeout' },
    { peer: third, state: 'connected' }
  )
  await pin.refreshClients()
  await flush()
  assert.equal(peerStatuses.value.get(first).key, 'connections.remote_peer_connecting')
  assert.equal(peerStatuses.value.get(first).lastFailure, true)
  assert.equal(peerStatuses.value.get(second).key, 'connections.remote_peer_disconnected')
  assert.equal(peerFailure.value, true)
  // The hint names the most specific failure code on the page.
  assert.equal(peerFailureKey.value, 'connections.remote_peer_failure_secure_mode')
  const [one, two, three] = draft.nodeDraft.value
  draft.bindNode(three.key)
  assert.equal(peerStatuses.value.has(third), false)
  assert.equal(peerFailureKey.value, 'connections.remote_peer_failure_secure_mode')
  draft.unbindNode(two.key)
  assert.equal(peerFailure.value, true)
  assert.equal(peerFailureKey.value, 'connections.remote_peer_failure_timeout')
  await tick(2999)
  assert.equal(requests.length, 2)
  await tick(1)
  await tick(30000)
  assert.equal(requests.length, 3, 'still connecting after the single follow-up')
  draft.unbindNode(one.key)
  assert.equal(peerStatuses.value.size, 0)
  assert.equal(peerFailure.value, false)
  assert.equal(peerFailureKey.value, 'connections.remote_peer_failure_hint')
})

test('startup and application wait silently for one follow-up, ordinary reads do not retry unknown states', async (t) => {
  const { api, host, requests, pin, draft, peerStatuses, peerFailure, tick } = await openPage(t, { enabled: false })
  api.read = () => Response.json({ status: true, known: false, peers: [] })
  await pin.setRemoteConnectEnabled(true)
  await flush()
  assert.equal(requests.length, 1)
  assert.equal(peerStatuses.value.size, 0)
  assert.equal(peerFailure.value, false)
  api.read = () => reply({ peer: first, state: 'connected' })
  await tick(3000)
  assert.equal(peerStatuses.value.get(first).key, 'connections.remote_peer_connected')
  await tick(30000)
  assert.equal(requests.length, 2)
  api.read = () => Response.json({ status: true, known: false, peers: [] })
  await pin.refreshClients()
  await flush()
  await tick(30000)
  assert.equal(requests.length, 3)
  assert.equal(peerStatuses.value.get(first).key, 'connections.remote_peer_connected')

  host.applyPending = true
  draft.bindNode(draft.nodeDraft.value[1].key)
  await draft.saveNodeDraft()
  await tick(3000)
  assert.equal(peerStatuses.value.size, 0)
  assert.equal(requests.length, 3)
  host.applyPending = false
  api.read = () => reply({ peer: second, state: 'unknown', error: null })
  await pin.refreshClients()
  await flush()
  assert.equal(peerStatuses.value.has(first), false, 'missing from the applied list')
  assert.equal(peerStatuses.value.has(second), false)
  api.read = () => reply({ peer: second, state: 'connected' })
  await tick(3000)
  assert.equal(requests.length, 5)
  assert.equal(peerStatuses.value.get(second).key, 'connections.remote_peer_connected')

  host.runtimeStateKnown = false
  draft.unbindNode(draft.nodeDraft.value[0].key)
  await draft.saveNodeDraft()
  await tick(3000)
  assert.equal(requests.length, 5)
  assert.equal(peerStatuses.value.size, 0)
})

test('a queued connection does not report a failure before EasyTier has tried it', async (t) => {
  const { api, peerStatuses, peerFailure, requests, tick } = await openPage(t, {
    read: () => reply({ peer: first, state: 'disconnected', error: null }),
  })
  assert.equal(peerStatuses.value.get(first).key, 'connections.remote_peer_connecting')
  assert.equal(peerFailure.value, false)
  api.read = () => reply({ peer: first, state: 'connected' })
  await tick(3000)
  assert.equal(peerStatuses.value.get(first).key, 'connections.remote_peer_connected')
  assert.equal(requests.length, 2)
})

test('refresh keeps a confirmed connection through unreadable replies until EasyTier reports failure', async (t) => {
  const { api, pin, peerStatuses, peerFailure, peerFailureKey, queryFailure, tick } = await openPage(t)
  const connected = peerStatuses.value.get(first)
  const pending = Promise.withResolvers()
  api.read = () => pending.promise
  await pin.refreshClients()
  await flush()
  assert.equal(peerStatuses.value.get(first), connected)
  pending.resolve(reply({ peer: first, state: 'unknown' }))
  await flush()
  assert.equal(peerStatuses.value.get(first), connected)
  assert.equal(queryFailure.value, 'unavailable')
  api.read = () => Response.json({ status: false }, { status: 503 })
  await pin.refreshClients()
  await flush()
  assert.equal(peerStatuses.value.get(first), connected)
  assert.equal(queryFailure.value, 'request_failed')
  api.read = ({ signal }) => new Promise((_, reject) => signal.addEventListener('abort', () => reject(signal.reason)))
  await pin.refreshClients()
  await flush()
  await tick(5000)
  assert.equal(peerStatuses.value.get(first), connected)
  assert.equal(queryFailure.value, 'request_timeout')
  assert.equal(peerFailure.value, false)
  api.read = () => reply({ peer: first, state: 'disconnected', error: 'refused' })
  await pin.refreshClients()
  await flush()
  assert.equal(peerStatuses.value.get(first).key, 'connections.remote_peer_disconnected')
  assert.equal(queryFailure.value, '')
  assert.equal(peerFailure.value, true)
  assert.equal(peerFailureKey.value, 'connections.remote_peer_failure_refused')
})

test('query errors are limited to safe codes and a replaced core invalidates the snapshot', async (t) => {
  const { api, pin, peerStatuses, queryFailure, peerFailure } = await openPage(t)
  for (const failure of ['owner_mismatch', 'rpc_error', first, 'target_changed']) {
    api.read = () => Response.json({ status: true, known: false, failure })
    await pin.refreshClients()
    await flush()
    assert.equal(queryFailure.value, failure === first ? 'unavailable' : failure)
    assert.equal(peerStatuses.value.has(first), failure !== 'target_changed')
    assert.equal(peerFailure.value, false)
  }
})

test('a timed-out startup read retries once with a fresh signal and can recover', async (t) => {
  const { api, pin, requests, queryFailure, peerStatuses, tick } = await openPage(t, { enabled: false })
  api.read = ({ signal }) => new Promise((_, reject) => signal.addEventListener('abort', () => reject(signal.reason)))
  await pin.setRemoteConnectEnabled(true)
  await flush()
  await tick(5000)
  assert.equal(requests[0].signal.aborted, true)
  assert.equal(queryFailure.value, '')

  api.read = ({ signal }) => {
    signal.throwIfAborted()
    return reply({ peer: first, state: 'connected' })
  }
  await tick(2999)
  assert.equal(requests.length, 1)
  await tick(1)
  assert.equal(requests[1].signal.aborted, false)
  assert.equal(peerStatuses.value.get(first).key, 'connections.remote_peer_connected')
  assert.equal(queryFailure.value, '')
  await tick(30000)
  assert.equal(requests.length, 2)
})

test('hiding the page aborts the active follow-up and ignores its late reply', async (t) => {
  const late = Promise.withResolvers()
  const { api, pin, requests, setHidden, peerStatuses, tick } = await openPage(t, { enabled: false })
  api.read = () => Response.json({ status: true, known: false, peers: [] })
  await pin.setRemoteConnectEnabled(true)
  await flush()
  api.read = () => late.promise
  await tick(3000)
  assert.equal(requests[1].signal.aborted, false)
  await setHidden(true)
  assert.equal(requests[1].signal.aborted, true)
  late.resolve(reply({ peer: first, state: 'connected' }))
  await tick(10000)
  assert.equal(peerStatuses.value.size, 0)
  assert.equal(requests.length, 2)
})

test('a failed startup follow-up shows the code once without polling', async (t) => {
  const { api, pin, requests, queryFailure, tick } = await openPage(t, { enabled: false })
  api.read = () => Response.json({ status: true, known: false, failure: 'core_unreachable' })
  await pin.setRemoteConnectEnabled(true)
  await flush()
  assert.equal(queryFailure.value, '')
  await tick(3000)
  assert.equal(queryFailure.value, 'core_unreachable')
  await tick(30000)
  assert.equal(requests.length, 2)
})

test('visibility changes retain confirmed status and distinguish a read error from a failed connection', async (t) => {
  const { api, pin, setHidden, peerStatuses, peerFailure, queryFailure } = await openPage(t)
  await setHidden(true)
  api.read = () => Response.json({ status: true, known: false, failure: 'timeout' })
  await setHidden(false)
  assert.equal(peerStatuses.value.get(first).key, 'connections.remote_peer_connected')
  assert.equal(peerFailure.value, false)
  assert.equal(queryFailure.value, 'timeout')
  api.read = () => reply({ peer: first, state: 'disconnected', error: 'refused' })
  await pin.refreshClients()
  await flush()
  assert.equal(queryFailure.value, '')
  assert.equal(peerFailure.value, true)
})

test('a temporary primary can report status without any saved binding', async (t) => {
  const { api, host, pin, startupPeer, peerStatuses, requests } = await openPage(t)
  Object.assign(host, { peerOverridden: true, customPeers: [], savedPeers: [] })
  api.read = () => reply({ peer: second, state: 'connected' })
  await pin.refreshClients()
  await flush()
  assert.equal(requests.length, 2)
  assert.equal(startupPeer.value, second)
  assert.deepEqual([...peerStatuses.value.keys()], [second])
})

test('failed list refresh resumes a cancelled connection check', async (t) => {
  const { api, pin, requests, tick, peerStatuses } = await openPage(t, {
    read: () => reply({ peer: first, state: 'connecting' }),
  })
  t.mock.method(console, 'error', () => {})
  globalThis.fetch.mock.mockImplementationOnce(() => Response.json({}, { status: 503 }))
  api.read = () => reply({ peer: first, state: 'connected' })
  assert.equal(await pin.refreshClients(), false)
  await flush()
  await tick(6000)
  assert.equal(requests.length, 2)
  assert.equal(peerStatuses.value.get(first).key, 'connections.remote_peer_connected')
})

test('renaming during startup keeps exactly one follow-up for a missing status', async (t) => {
  const { api, pin, draft, requests, tick, queryFailure, peerStatuses } = await openPage(t, { enabled: false })
  api.read = () => Response.json({ status: true, known: false, failure: 'core_unreachable' })
  await pin.setRemoteConnectEnabled(true)
  await flush()
  draft.editNode(draft.nodeDraft.value[0])
  draft.editingNodeName.value = 'New name'
  draft.saveEditedNode()
  await draft.saveNodeDraft()
  await flush()
  assert.equal(queryFailure.value, '')
  assert.equal(requests.length, 2)
  api.read = () => reply({ peer: first, state: 'connected' })
  await tick(3000)
  await tick(30000)
  assert.equal(requests.length, 3)
  assert.equal(peerStatuses.value.get(first).key, 'connections.remote_peer_connected')
})

test('a changed binding starts with no cached connection even when a peer is reused', async (t) => {
  const { api, pin, host, peerStatuses } = await openPage(t)
  assert.equal(peerStatuses.value.get(first).key, 'connections.remote_peer_connected')
  host.customPeers = [second, first]
  api.read = () => Response.json({ status: true, known: false, peers: [] })
  await pin.refreshClients()
  await flush()
  assert.equal(peerStatuses.value.size, 0)
})

test('an applied address replaces the in-flight query, a name-only save keeps the result and reads again', async (t) => {
  const old = Promise.withResolvers()
  const { api, draft, requests, peerStatuses, peerFailure, tick } = await openPage(t, { read: () => old.promise })
  draft.editNode(draft.nodeDraft.value[0])
  draft.editingNodeAddress.value = 'new.example:1234'
  draft.saveEditedNode()
  const peer = 'udp://new.example:1234'
  api.read = () => reply({ peer, state: 'connected', error: null })
  await draft.saveNodeDraft()
  await flush()
  assert.equal(requests[0].signal.aborted, true)
  assert.equal(requests.length, 2)
  old.resolve(reply({ peer: first, state: 'connecting', error: 'other' }))
  await flush()
  assert.deepEqual([...peerStatuses.value.keys()], [peer])
  assert.equal(peerStatuses.value.get(peer).key, 'connections.remote_peer_connected')
  assert.equal(peerFailure.value, false)
  draft.editNode(draft.nodeDraft.value[0])
  draft.editingNodeName.value = 'Updated'
  draft.saveEditedNode()
  await draft.saveNodeDraft()
  await tick(3000)
  assert.equal(requests.length, 3, 'the finished save reads the unchanged list again')
  assert.equal(peerStatuses.value.get(peer).key, 'connections.remote_peer_connected')
})

test('a failed save resumes the read its start cancelled and fills the results', async (t) => {
  const old = Promise.withResolvers()
  const { api, draft, requests, pin, peerStatuses } = await openPage(t, { read: () => old.promise })
  assert.equal(requests.length, 1)
  assert.equal(peerStatuses.value.size, 0)
  const snapshot = pin.remoteConnect.value
  globalThis.fetch.mock.mockImplementationOnce(() => Response.json({ status: false, saved: false, code: 'invalid_settings' }))
  api.read = () => reply({ peer: first, state: 'connected' })
  draft.editNode(draft.nodeDraft.value[0])
  draft.editingNodeName.value = 'Updated'
  draft.saveEditedNode()
  await draft.saveNodeDraft()
  await flush()
  assert.equal(requests[0].signal.aborted, true, 'starting the save retires the first read')
  assert.equal(pin.remoteConnect.value, snapshot, 'the failed save leaves the host snapshot unchanged')
  assert.equal(requests.length, 2, 'the finished save reads again')
  assert.equal(peerStatuses.value.get(first).key, 'connections.remote_peer_connected')
})

test('a finished save reschedules the follow-up read of a connecting peer', async (t) => {
  const { draft, requests, peerStatuses, tick } = await openPage(t, {
    read: () => reply({ peer: first, state: 'connecting', error: null }),
  })
  assert.equal(requests.length, 1)
  assert.equal(peerStatuses.value.get(first).key, 'connections.remote_peer_connecting')
  draft.editNode(draft.nodeDraft.value[0])
  draft.editingNodeName.value = 'Updated'
  draft.saveEditedNode()
  await draft.saveNodeDraft()
  await flush()
  assert.equal(requests.length, 2, 'the finished save reads the unchanged list again')
  assert.equal(peerStatuses.value.get(first).key, 'connections.remote_peer_connecting')
  await tick(2999)
  assert.equal(requests.length, 2)
  await tick(1)
  assert.equal(requests.length, 3, 'the follow-up is scheduled again')
  await tick(30000)
  assert.equal(requests.length, 3, 'still a single follow-up')
})

test('a failed query clears stale failures without diagnosing a node or retrying', async (t) => {
  const { api, requests, pin, peerStatuses, peerFailure, tick } = await openPage(t, {
    read: () => reply({ peer: first, state: 'disconnected', error: 'timeout' }),
  })
  assert.equal(peerFailure.value, true)
  await tick(3000)
  assert.equal(requests.length, 1)
  api.read = () => Response.json({ status: false }, { status: 503 })
  await pin.refreshClients()
  await flush()
  assert.equal(peerStatuses.value.size, 0)
  assert.equal(peerFailure.value, false)
  await tick(30000)
  assert.equal(requests.length, 2)
})

test('a request the host never answers leaves the badge hidden without a follow-up', async (t) => {
  const { requests, pin, peerStatuses, peerFailure, tick } = await openPage(t, {
    read: (options) => new Promise((_, reject) => options.signal.addEventListener('abort', () => reject(new Error('aborted')))),
  })
  assert.equal(requests.length, 1)
  assert.equal(peerStatuses.value.size, 0)
  await tick(4999)
  assert.equal(peerStatuses.value.size, 0)
  await tick(1)
  assert.equal(peerStatuses.value.size, 0)
  assert.equal(peerFailure.value, false)
  await tick(30000)
  assert.equal(requests.length, 1)
  // The next manual refresh starts a fresh read with its own deadline.
  await pin.refreshClients()
  await flush()
  assert.equal(requests.length, 2)
})

test('refresh, hiding, switching off and unmount retire stale responses and scheduled reads', async (t) => {
  const old = Promise.withResolvers()
  const { api, requests, pin, peerStatuses, setHidden, close, tick } = await openPage(t, { read: () => old.promise })
  api.read = () => reply({ peer: first, state: 'connecting', error: null })
  await pin.refreshClients()
  await flush()
  assert.equal(requests[0].signal.aborted, true)
  old.resolve(reply({ peer: first, state: 'disconnected', error: 'refused' }))
  await flush()
  assert.equal(peerStatuses.value.get(first).key, 'connections.remote_peer_connecting')
  await setHidden(true)
  await tick(4000)
  assert.equal(requests.length, 2)
  await setHidden(false)
  assert.equal(requests.length, 3)
  await pin.setRemoteConnectEnabled(false)
  await tick(4000)
  assert.equal(requests.length, 3)
  assert.equal(peerStatuses.value.size, 0)
  const late = Promise.withResolvers()
  api.read = () => late.promise
  await pin.setRemoteConnectEnabled(true)
  await nextTick()
  close()
  assert.equal(requests[3].signal.aborted, true)
  late.resolve(reply({ peer: first, state: 'connecting' }))
  await flush()
  await setHidden(false)
  await tick(30000)
  assert.equal(requests.length, 4)
  assert.equal(peerStatuses.value.size, 0)
})
