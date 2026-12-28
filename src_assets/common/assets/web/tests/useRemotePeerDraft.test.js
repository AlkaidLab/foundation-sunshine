import assert from 'node:assert/strict'
import test from 'node:test'
import { nextTick, watch } from 'vue'
import { usePin } from '../composables/usePin.js'
import { useRemotePeerDraft } from '../composables/useRemotePeerDraft.js'

const first = 'udp://one.example:11010'
const second = 'tcp://two.example:443'
const third = 'udp://three.example:11010'
const base = {
  peers: [first, second, third],
  peerNames: { [second]: 'Two', [first]: 'One' },
  boundPeers: [second, first],
}

async function openDraft(t) {
  const pin = usePin()
  const onSaved = t.mock.fn()
  const draft = useRemotePeerDraft(pin, (key) => key, onSaved)
  const posts = []
  const host = { settings: base, enabled: true, conflict: false, available: true, reads: 0 }
  t.mock.method(globalThis, 'fetch', async (url, options) => {
    if (url === '/api/clients/list') {
      host.reads++
      if (!host.available) return Response.json({ status: false }, { status: 503 })
      const { peers, peerNames, boundPeers } = host.settings
      return Response.json({
        status: true, named_certs: [],
        remoteConnect: { enabled: host.enabled, credentialsConfigured: true, savedPeers: peers, peerNames, customPeers: boundPeers },
      })
    }
    if (url === '/api/remote-connect/enabled') {
      const payload = JSON.parse(options.body)
      posts.push(payload)
      host.enabled = payload.enabled
      return Response.json({ status: true, saved: true, enabled: host.enabled, running: host.enabled })
    }
    assert.equal(url, '/api/remote-connect/custom-peer')
    assert.equal(options.method, 'POST')
    const payload = JSON.parse(options.body)
    posts.push(payload)
    if (host.conflict) return Response.json({ code: 'peer_conflict', saved: false }, { status: 409 })
    const { peers, peerNames, boundPeers } = payload
    if (host.enabled && !boundPeers.length && !payload.confirmStop) {
      return Response.json({ code: 'stop_confirmation_required', saved: false }, { status: 409 })
    }
    host.settings = { peers, peerNames, boundPeers }
    host.enabled = host.enabled && !!boundPeers.length
    return Response.json({ status: true, saved: true, ...host.settings, enabled: host.enabled })
  })
  draft.openRemoteManagement()
  await pin.refreshClients()
  return { pin, draft, host, posts, onSaved }
}

test('starting with unsaved bindings requires confirmation and saves before enabling', async (t) => {
  const { pin, draft, host, posts } = await openDraft(t)
  host.enabled = false
  await pin.refreshClients()
  draft.makePrimary(draft.nodeDraft.value[0].key)
  draft.setRemoteConnectEnabled(true)
  assert.equal(draft.startConfirm.value, true)
  assert.deepEqual(posts, [])
  draft.startConfirm.value = false
  await draft.confirmStart()
  assert.deepEqual(posts, [])
  assert.equal(draft.nodeDraftDirty.value, true)
  draft.setRemoteConnectEnabled(true)
  await Promise.all([draft.confirmStart(), draft.confirmStart()])
  assert.equal(posts.length, 2)
  assert.deepEqual(posts[0].boundPeers, [first, second])
  assert.deepEqual(posts[1], { enabled: true })
  assert.equal(draft.nodeDraftDirty.value, false)
  assert.equal(pin.remoteConnect.value.enabled, true)
  draft.unbindNode(draft.nodeDraft.value[0].key)
  await draft.setRemoteConnectEnabled(false)
  assert.deepEqual(posts[2], { enabled: false })
  assert.equal(draft.nodeDraftDirty.value, true)
})

test('a first node can start after confirmation, a conflicting save never starts the old bindings', async (t) => {
  const { pin, draft, host, posts } = await openDraft(t)
  host.settings = { peers: [], peerNames: {}, boundPeers: [] }
  host.enabled = false
  await pin.refreshClients()
  await nextTick()
  assert.equal(draft.remoteSwitchDisabled.value, true)
  draft.openAddNode()
  draft.newNodeAddress.value = first
  draft.addSingleNode()
  assert.equal(draft.remoteSwitchDisabled.value, false)
  draft.setRemoteConnectEnabled(true)
  host.conflict = true
  await draft.confirmStart()
  assert.equal(posts.length, 1)
  assert.equal(host.enabled, false)
  assert.equal(draft.nodeDraftConflict.value, true)
  assert.equal(draft.remoteSwitchDisabled.value, true)
  assert.deepEqual(draft.boundPeersDraft.value, [first])
})

test('a forced startup peer and switch prevent confirming a stop that cannot take effect', async (t) => {
  const { pin, draft, posts } = await openDraft(t)
  Object.assign(pin.remoteConnect.value, { enabledOverridden: true, peerOverridden: true })
  for (const node of draft.nodeDraft.value) draft.unbindNode(node.key)
  assert.equal(draft.stopBlocked.value, true)
  await draft.saveNodeDraft()
  assert.equal(draft.clearNodesConfirm.value, false)
  assert.deepEqual(posts, [])
})

test('saved nodes have an explicit selectable binding state with the three-node limit', async (t) => {
  const { draft } = await openDraft(t)
  const [firstNode, secondNode, thirdNode] = draft.nodeDraft.value
  assert.equal(draft.isBound(secondNode.peer), true)
  assert.equal(draft.isBound(firstNode.peer), true)
  assert.equal(draft.isBound(thirdNode.peer), false)
  draft.bindNode(thirdNode.key)
  assert.deepEqual(draft.boundPeersDraft.value, [second, first, third])
  assert.equal(draft.isBound(thirdNode.peer), true)
  draft.unbindNode(secondNode.key)
  assert.deepEqual(draft.boundPeersDraft.value, [first, third])
  draft.makePrimary(thirdNode.key)
  assert.deepEqual(draft.boundPeersDraft.value, [third, first])
})

test('the first newly added node is bound automatically when no node is currently bound', async (t) => {
  const { pin, draft, host } = await openDraft(t)
  host.settings = { peers: [], peerNames: {}, boundPeers: [] }
  await pin.refreshClients()
  await nextTick()
  draft.openAddNode()
  draft.newNodeAddress.value = 'first.example:11010'
  draft.addSingleNode()
  assert.deepEqual(draft.boundPeersDraft.value, ['udp://first.example:11010'])
  assert.equal(draft.isBound('udp://first.example:11010'), true)
})

test('the first selected batch node is bound automatically when the binding list is empty', async (t) => {
  const { pin, draft, host } = await openDraft(t)
  host.settings = { peers: [], peerNames: {}, boundPeers: [] }
  await pin.refreshClients()
  await nextTick()
  draft.openAddNode()
  draft.openBatchNodes()
  draft.batchNodeInput.value = 'first.example:11010\nsecond.example:11010'
  draft.parseBatchNodes()
  draft.addBatchNodes()
  assert.deepEqual(draft.boundPeersDraft.value, ['udp://first.example:11010'])
})

test('a clean draft follows names, binding order and catalogue changes without replacing unchanged rows', async (t) => {
  const { pin, draft, host } = await openDraft(t)
  const original = draft.nodeDraft.value[0]
  host.settings = { ...base, peerNames: { [first]: 'One', [second]: 'Two' } }
  await pin.refreshClients()
  assert.equal(draft.nodeDraft.value[0], original)
  host.settings.peerNames[first] = 'Renamed'
  await pin.refreshClients()
  assert.equal(draft.nodeDraft.value[0].name, 'Renamed')
  host.settings.boundPeers = [first, second]
  await pin.refreshClients()
  assert.deepEqual(draft.boundPeersDraft.value, [first, second])
  host.settings.peers = [second, first]
  await pin.refreshClients()
  assert.deepEqual(draft.nodeDraft.value.map((node) => node.peer), [second, first])
  assert.equal(draft.nodeDraftDirty.value, false)
  assert.equal(draft.nodeDraftConflict.value, false)
})

test('inline editing survives polling and reopening, and cancelling a clean edit adopts the latest list', async (t) => {
  const { pin, draft, host, posts } = await openDraft(t)
  const row = draft.nodeDraft.value[0]
  draft.editNode(row)
  draft.editingNodeAddress.value = 'unfinished:'
  draft.editingNodeName.value = 'Local edit'
  await pin.refreshClients()
  assert.equal(draft.nodeDraftConflict.value, false)
  draft.closeRemoteManagement()
  host.settings = { ...base, peerNames: { [first]: 'Remote edit' } }
  await pin.refreshClients()
  draft.openRemoteManagement()
  assert.equal(draft.editingNodeKey.value, row.key)
  assert.equal(draft.editingNodeAddress.value, 'unfinished:')
  assert.equal(draft.editingNodeName.value, 'Local edit')
  assert.equal(draft.nodeDraftConflict.value, true)
  await draft.saveNodeDraft()
  assert.equal(posts.length, 0)
  draft.cancelEditNode()
  await nextTick()
  assert.equal(draft.nodeDraft.value[0].name, 'Remote edit')
  assert.equal(draft.nodeDraftConflict.value, false)
})

test('a local binding change cannot overwrite another window’s catalogue or names', async (t) => {
  const { pin, draft, host, posts } = await openDraft(t)
  draft.makePrimary(draft.nodeDraft.value[0].key)
  await pin.refreshClients()
  assert.equal(draft.nodeDraftCanSave.value, true)
  host.settings = { ...base, peers: [first, second] }
  await pin.refreshClients()
  assert.equal(draft.nodeDraftConflict.value, true)
  host.settings = { ...base, peerNames: { [second]: 'Remote' } }
  await pin.refreshClients()
  assert.deepEqual(draft.boundPeersDraft.value, [first, second])
  assert.equal(draft.nodeDraft.value[1].name, 'Two')
  assert.equal(draft.nodeDraftCanSave.value, false)
  await draft.saveNodeDraft()
  assert.equal(posts.length, 0)
  draft.discardNodeDraft()
  assert.equal(draft.nodeDraft.value[1].name, 'Remote')
  assert.deepEqual(draft.boundPeersDraft.value, base.boundPeers)
  assert.equal(draft.nodeDraftDirty.value, false)
  assert.equal(draft.nodeDraftConflict.value, false)
})

test('a late poll cannot clear a conflict detected by a newer refresh', async (t) => {
  const { pin, draft, host, posts } = await openDraft(t)
  draft.removeNode(draft.nodeDraft.value[2].key)
  const delayed = Promise.withResolvers()
  globalThis.fetch.mock.mockImplementationOnce(() => delayed.promise)
  const poll = pin.refreshClients()
  host.settings = { ...base, boundPeers: [third] }
  await pin.refreshClients()
  assert.equal(draft.nodeDraftConflict.value, true)
  delayed.resolve(Response.json({
    status: true, named_certs: [],
    remoteConnect: { enabled: true, savedPeers: base.peers, peerNames: base.peerNames, customPeers: base.boundPeers },
  }))
  await poll
  assert.equal(draft.nodeDraftConflict.value, true)
  await draft.saveNodeDraft()
  assert.equal(posts.length, 0)
  draft.discardNodeDraft()
  assert.deepEqual(draft.boundPeersDraft.value, [third])
})

test('a changed binding order invalidates an open unbind-all confirmation', async (t) => {
  const { pin, draft, host, posts } = await openDraft(t)
  for (const node of draft.nodeDraft.value) draft.unbindNode(node.key)
  await draft.saveNodeDraft()
  assert.equal(draft.clearNodesConfirm.value, true)
  await pin.refreshClients()
  assert.equal(draft.clearNodesConfirm.value, true)
  host.settings = { ...base, boundPeers: [first, second] }
  await pin.refreshClients()
  assert.equal(draft.clearNodesConfirm.value, false)
  assert.equal(draft.nodeDraftConflict.value, true)
  await draft.confirmSaveNodeDraft()
  await draft.saveNodeDraft()
  assert.deepEqual(draft.boundPeersDraft.value, [])
  assert.equal(posts.length, 0)
})

test('names are compared like the host compares them: ASCII case folds, other letters stay distinct', async (t) => {
  const { pin, draft, host } = await openDraft(t)
  host.settings = { ...base, peerNames: { [first]: 'Home', [second]: 'É' } }
  await pin.refreshClients()
  await nextTick()
  const [, accentUpper] = draft.nodeDraft.value
  assert.deepEqual(draft.nodeDraft.value.map((node) => node.name), ['Home', 'É', ''])

  draft.openAddNode()
  draft.newNodeAddress.value = 'fourth.example:11010'
  draft.newNodeName.value = 'é'
  assert.equal(draft.newNodeNameError.value, '', 'é is distinct from É')
  draft.addSingleNode()
  const accentLower = draft.nodeDraft.value[3]
  assert.equal(accentLower.name, 'é')

  // The catalogue side used to fold all of Unicode, so é clashed with É on another node.
  draft.editNode(accentLower)
  draft.editingNodeAddress.value = 'udp://fourth.example:11011'
  assert.equal(draft.editingNodeNameError.value, '')
  draft.saveEditedNode()
  assert.equal(draft.editingNodeKey.value, null)
  assert.equal(draft.nodeDraft.value[3].peer, 'udp://fourth.example:11011')

  draft.openAddNode()
  draft.newNodeAddress.value = 'fifth.example:11010'
  draft.newNodeName.value = 'hOmE'
  assert.equal(draft.newNodeNameError.value, 'connections.remote_custom_duplicate_name', 'ASCII case still folds')
  draft.addSingleNode()
  assert.equal(draft.nodeDraft.value.length, 4, 'a duplicate name is not added')

  draft.editNode(accentUpper)
  draft.editingNodeName.value = 'home'
  assert.equal(draft.editingNodeNameError.value, 'connections.remote_custom_duplicate_name')
})

test('save sends the original snapshot and the next confirmed save uses the newly saved base', async (t) => {
  const { draft, posts, onSaved } = await openDraft(t)
  const conflictChanged = t.mock.fn()
  t.after(watch(draft.nodeDraftConflict, conflictChanged))
  draft.editNode(draft.nodeDraft.value[0])
  draft.editingNodeName.value = 'Local'
  draft.saveEditedNode()
  draft.makePrimary(draft.nodeDraft.value[0].key)
  await draft.saveNodeDraft()
  const saved = { ...base, peerNames: { ...base.peerNames, [first]: 'Local' }, boundPeers: [first, second] }
  assert.deepEqual(posts, [{ ...saved, expected: base }])
  assert.equal(draft.nodeDraftDirty.value, false)
  for (const node of draft.nodeDraft.value) draft.unbindNode(node.key)
  await draft.saveNodeDraft()
  assert.equal(posts.length, 1)
  await draft.confirmSaveNodeDraft()
  assert.deepEqual(posts[1], { ...saved, boundPeers: [], expected: saved, confirmStop: true })
  assert.equal(onSaved.mock.callCount(), 2)
  assert.equal(draft.clearNodesConfirm.value, false)
  assert.equal(conflictChanged.mock.callCount(), 0, 'the host echo of a successful save never displays a conflict')
})

test('enabling the host in another window before unbinding requires confirmation without discarding edits', async (t) => {
  const { draft, pin, host, posts, onSaved } = await openDraft(t)
  host.enabled = false
  await pin.refreshClients()
  for (const node of draft.nodeDraft.value) draft.unbindNode(node.key)
  draft.removeNode(draft.nodeDraft.value[2].key)
  host.enabled = true
  await draft.saveNodeDraft()
  assert.equal(posts.length, 1)
  assert.equal(posts[0].confirmStop, undefined)
  assert.equal(host.enabled, true)
  assert.equal(pin.remoteConnect.value.enabled, true)
  assert.equal(draft.clearNodesConfirm.value, true)
  assert.equal(draft.nodeDraftConflict.value, false)
  assert.equal(draft.nodeDraft.value.length, 2)
  assert.equal(onSaved.mock.callCount(), 0)

  await draft.confirmSaveNodeDraft()
  assert.deepEqual(posts[1], { ...posts[0], confirmStop: true })
  assert.equal(host.enabled, false)
  assert.equal(draft.clearNodesConfirm.value, false)
  assert.equal(onSaved.mock.callCount(), 1)
})

test('HTTP 409 on confirmation refreshes the host and keeps the local draft until explicit discard', async (t) => {
  const { draft, host, posts, onSaved } = await openDraft(t)
  for (const node of draft.nodeDraft.value) draft.removeNode(node.key)
  await draft.saveNodeDraft()
  host.conflict = true
  host.settings = { ...base, boundPeers: [third] }
  await draft.confirmSaveNodeDraft()
  assert.deepEqual(posts, [{ peers: [], peerNames: {}, boundPeers: [], expected: base, confirmStop: true }])
  assert.equal(host.reads, 2)
  assert.equal(onSaved.mock.callCount(), 0)
  assert.equal(draft.clearNodesConfirm.value, false)
  assert.equal(draft.nodeDraftConflict.value, true)
  assert.deepEqual(draft.nodeDraft.value, [])
  await draft.confirmSaveNodeDraft()
  await draft.saveNodeDraft()
  assert.equal(posts.length, 1)
  draft.discardNodeDraft()
  assert.deepEqual(draft.boundPeersDraft.value, [third])
  assert.equal(draft.nodeDraftConflict.value, false)
})

test('an unavailable refresh after HTTP 409 cannot discard edits against the cached list or retry the save', async (t) => {
  const { draft, pin, host, posts } = await openDraft(t)
  t.mock.method(console, 'error', () => {})
  draft.removeNode(draft.nodeDraft.value[2].key)
  host.available = false
  host.conflict = true
  await draft.saveNodeDraft()
  assert.equal(pin.remoteConnectLoaded.value, false)
  assert.equal(pin.listError.value, 'HTTP 503')
  draft.discardNodeDraft()
  await draft.saveNodeDraft()
  assert.equal(posts.length, 1)
  assert.equal(draft.nodeDraftConflict.value, true)
  assert.equal(draft.nodeDraft.value.length, 2)
  host.available = true
  host.settings = { ...base, boundPeers: [third] }
  await pin.refreshClients()
  assert.equal(draft.nodeDraftCanSave.value, false)
  draft.discardNodeDraft()
  assert.deepEqual(draft.boundPeersDraft.value, [third])
})

test('adding nodes keeps typed input and batch selections when another window edits the list', async (t) => {
  const { pin, draft, host } = await openDraft(t)
  draft.openAddNode()
  draft.newNodeAddress.value = 'new.example:100'
  host.settings = { ...base, peers: [first, second] }
  await pin.refreshClients()
  assert.equal(draft.nodeDraftConflict.value, true)
  assert.equal(draft.newNodeAddress.value, 'new.example:100')
  draft.openBatchNodes()
  draft.batchNodeInput.value = 'new.example:11010'
  draft.parseBatchNodes()
  host.settings = { ...base, boundPeers: [third] }
  await pin.refreshClients()
  assert.equal(draft.batchSelectedCount.value, 1)
  assert.deepEqual(draft.boundPeersDraft.value, base.boundPeers)
  draft.addBatchNodes()
  await nextTick()
  assert.equal(draft.nodeDraft.value.at(-1).peer, 'udp://new.example:11010')
  assert.equal(draft.nodeDraftConflict.value, true)
  assert.equal(draft.nodeDraftCanSave.value, false)
})

test('changing batch text immediately drops identified rows and requires a fresh parse', async (t) => {
  const { draft } = await openDraft(t)
  draft.openAddNode()
  draft.openBatchNodes()
  draft.batchNodeInput.value = 'old.example:11010'
  draft.parseBatchNodes()
  assert.equal(draft.batchSelectedCount.value, 1)
  draft.batchNodeInput.value = 'new.example:11010'
  assert.deepEqual(draft.batchCandidates.value, [])
  assert.equal(draft.batchSelectedCount.value, 0)
  draft.addBatchNodes()
  assert.equal(draft.batchNodesOpen.value, true)
  assert.equal(draft.nodeDraftDirty.value, false)
  draft.parseBatchNodes()
  draft.addBatchNodes()
  assert.deepEqual(draft.nodeDraft.value.map((node) => node.peer), [...base.peers, 'udp://new.example:11010'])
})
