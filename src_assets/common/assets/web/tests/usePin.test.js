import test from 'node:test'
import assert from 'node:assert/strict'

import { formatHdrNits, isColorProfileFile, usePin } from '../composables/usePin.js'
import { maskEasyTierPeer, normalizeEasyTierPeer, parseEasyTierPeerCandidates, parseEasyTierPeerList, peerCatalogueChanged } from '../utils/easyTierPeer.js'

const jsonResponse = (data, { ok = true, status = 200 } = {}) => ({
  ok,
  status,
  json: async () => data,
})

test('recognizes ICC and ICM color profiles case-insensitively', () => {
  assert.equal(isColorProfileFile('display.icc'), true)
  assert.equal(isColorProfileFile('display.ICM'), true)
  assert.equal(isColorProfileFile('display.IcC'), true)
  assert.equal(isColorProfileFile('display.icc.backup'), false)
  assert.equal(isColorProfileFile('displayXicc'), false)
  assert.equal(isColorProfileFile(null), false)
})

test('normalizes common EasyTier address input and defaults a bare address to UDP', () => {
  assert.equal(normalizeEasyTierPeer('  server.example:011010  '), 'udp://server.example:11010')
  assert.equal(normalizeEasyTierPeer('TCP://NODE.EXAMPLE.:443'), 'tcp://node.example:443')
  assert.equal(normalizeEasyTierPeer('示例.中国:11010'), 'udp://xn--fsq092h.xn--fiqs8s:11010')
  assert.equal(normalizeEasyTierPeer('示例。中国:11010'), 'udp://xn--fsq092h.xn--fiqs8s:11010')
  assert.equal(normalizeEasyTierPeer('示例．中国｡:11010'), 'udp://xn--fsq092h.xn--fiqs8s:11010')
  assert.equal(normalizeEasyTierPeer('示例。中国:11010'), 'udp://xn--fsq092h.xn--fiqs8s:11010')
  assert.equal(normalizeEasyTierPeer('tcp://服务.公司.cn:443'), 'tcp://xn--zfr188b.xn--55qx5d.cn:443')
  assert.equal(normalizeEasyTierPeer('udp://192.0.2.10:11010'), 'udp://192.0.2.10:11010')
  assert.equal(normalizeEasyTierPeer('udp://[2001:db8::1]:11010'), 'udp://[2001:db8::1]:11010')
  assert.equal(normalizeEasyTierPeer(''), '')
})

test('masks saved peer host and port while retaining transport and address shape', () => {
  assert.equal(maskEasyTierPeer('udp://192.168.1.42:11010'), 'udp://192.168.**.**:*****')
  assert.equal(maskEasyTierPeer('tcp://home.example.com:443'), 'tcp://h***.e***.c***:***')
  assert.equal(maskEasyTierPeer('udp://[2001:db8::1]:11010'), 'udp://[2001:db8:****:****]:*****')
})

test('rejects invalid EasyTier addresses without guessing a transport', () => {
  for (const peer of [
    'https://server.example:11010',
    'server.example',
    'server.example:0',
    'server.example:65536',
    'server.example:abc',
    'tcp://user@server.example:11010',
    'tcp://server.example:11010/path',
    '2001:db8::1:11010',
    'udp://[invalid]:11010',
  ]) {
    assert.equal(normalizeEasyTierPeer(peer), null, peer)
  }
})

test('parses a peer catalogue and rejects duplicate or invalid entries', () => {
  assert.deepEqual(parseEasyTierPeerList('node.example:11010'), ['udp://node.example:11010'])
  assert.deepEqual(parseEasyTierPeerList('node-one.example:11010\ntcp://node-two.example:11010\nnode-three.example:11010'), [
    'udp://node-one.example:11010',
    'tcp://node-two.example:11010',
    'udp://node-three.example:11010',
  ])
  assert.deepEqual(parseEasyTierPeerList('one.example:11010\ntwo.example:11010'), [
    'udp://one.example:11010',
    'udp://two.example:11010',
  ])
  assert.equal(parseEasyTierPeerList('one.example:11010\nONE.example:011010\nthree.example:11010'), null)
  assert.equal(parseEasyTierPeerList('https://one.example:11010'), null)
  assert.equal(parseEasyTierPeerList('示例.中国:11010\nudp://xn--fsq092h.xn--fiqs8s:11010'), null)
  assert.deepEqual(parseEasyTierPeerList('udp://same.example:11010\ntcp://same.example:11010'), [
    'udp://same.example:11010',
    'tcp://same.example:11010',
  ])
})

test('batch peer identification preserves each line, normalizes valid addresses, and flags duplicates', () => {
  assert.deepEqual(parseEasyTierPeerCandidates('node.example:11010\ninvalid address\nTCP://NODE.example:11010\nnew.example:22000', ['udp://node.example:11010']), [
    { raw: 'node.example:11010', peer: 'udp://node.example:11010', duplicate: true },
    { raw: 'invalid address', peer: '', duplicate: false },
    { raw: 'TCP://NODE.example:11010', peer: 'tcp://node.example:11010', duplicate: false },
    { raw: 'new.example:22000', peer: 'udp://new.example:22000', duplicate: false },
  ])
})

test('an empty authoritative client list clears stale devices after unpairing', async () => {
  const originalFetch = globalThis.fetch
  globalThis.fetch = async () => jsonResponse({ status: true, named_certs: [] })
  try {
    const pin = usePin()
    pin.clients.value = [{ uuid: 'removed', name: 'Old device' }]
    await pin.refreshClients()
    assert.deepEqual(pin.clients.value, [])
  } finally { globalThis.fetch = originalFetch }
})

test('remote access status and client permissions load from the same authenticated list snapshot', async (t) => {
  t.mock.method(globalThis, 'fetch', async (url) => {
    assert.equal(url, '/api/clients/list')
    return jsonResponse({
      status: true,
      named_certs: [],
      remoteConnect: {
        enabled: true,
        running: true,
        applyPending: false,
        runtimeStateKnown: true,
        runtimeAvailable: true,
        credentialsConfigured: true,
      },
    })
  })
  const pin = usePin((key) => key)

  assert.equal(await pin.refreshClients(), true)
  assert.deepEqual(pin.remoteConnect.value, {
    canApproveEnrollment: false,
    activeInviteId: undefined,
    enabled: true,
    running: true,
    applyPending: false,
    runtimeStateKnown: true,
    runtimeAvailable: true,
    credentialsConfigured: true,
    peerOverridden: false,
    enabledOverridden: false,
    savedPeers: [],
    peerNames: {},
    customPeer: '',
    customPeers: [],
  })
  assert.equal(pin.remoteConnectLoaded.value, true)
})

test('saving three custom peers updates the node list and runtime status', async (t) => {
  t.mock.method(globalThis, 'fetch', async (url, options) => {
    assert.equal(url, '/api/remote-connect/custom-peer')
    assert.deepEqual(JSON.parse(options.body), { peers: [
      'udp://own-server.example:11010',
      'tcp://backup-one.example:11010',
      'udp://backup-two.example:11010',
    ], boundPeers: [
      'udp://own-server.example:11010',
      'tcp://backup-one.example:11010',
      'udp://backup-two.example:11010',
    ], peerNames: {} })
    return jsonResponse({
      status: true,
      saved: true,
      peer: 'udp://own-server.example:11010',
      peers: ['udp://own-server.example:11010', 'tcp://backup-one.example:11010', 'udp://backup-two.example:11010'],
      boundPeers: ['udp://own-server.example:11010', 'tcp://backup-one.example:11010', 'udp://backup-two.example:11010'],
      enabled: true,
      running: true,
      applyPending: false,
    })
  })
  const pin = usePin((key) => key)

  assert.equal(await pin.saveRemoteCustomPeers([' own-server.example:011010 ', 'TCP://BACKUP-ONE.EXAMPLE:11010', 'backup-two.example:11010']), true)
  assert.equal(pin.remoteConnect.value.customPeer, 'udp://own-server.example:11010')
  assert.deepEqual(pin.remoteConnect.value.customPeers, [
    'udp://own-server.example:11010',
    'tcp://backup-one.example:11010',
    'udp://backup-two.example:11010',
  ])
  assert.equal(pin.remoteConnect.value.running, true)
})

test('invalid custom peer input is rejected before sending a request', async (t) => {
  let requests = 0
  t.mock.method(globalThis, 'fetch', async () => {
    requests += 1
    return jsonResponse({ status: true })
  })
  const pin = usePin((key) => key)
  assert.equal(await pin.saveRemoteCustomPeers(['https://server.example:11010']), false)
  assert.equal(await pin.saveRemoteCustomPeers(['']), false)
  assert.equal(requests, 0)
  assert.equal(pin.remoteConnectMessage.value, 'connections.remote_custom_invalid')
})

test('discarded node edits are clean even when the host sorted the name map by address', () => {
  const peers = ['udp://z.example:11010', 'udp://a.example:11010', 'tcp://other.example:443']
  const names = { [peers[1]]: 'Alpha', [peers[0]]: 'Zulu' }
  const nodes = peers.map((peer) => ({ peer, name: names[peer] || '' }))
  assert.equal(peerCatalogueChanged(nodes, peers, names), false)
  nodes[0].name = ''
  assert.equal(peerCatalogueChanged(nodes, peers, names), true)
  nodes[0].name = 'Zulu'
  assert.equal(peerCatalogueChanged(nodes, peers, names), false)
  assert.equal(peerCatalogueChanged([...nodes].reverse(), peers, names), true)
  assert.equal(peerCatalogueChanged(nodes.slice(1), peers, names), true)
})

test('saving a peer catalogue and a separate bound list sends both lists', async (t) => {
  t.mock.method(globalThis, 'fetch', async (url, options) => {
    assert.equal(url, '/api/remote-connect/custom-peer')
    assert.deepEqual(JSON.parse(options.body), {
      peers: ['udp://one.example:11010', 'udp://two.example:11010', 'udp://three.example:11010', 'udp://four.example:11010'],
      peerNames: { 'udp://one.example:11010': '家里节点', 'udp://two.example:11010': '备用节点二' },
      boundPeers: ['udp://two.example:11010', 'udp://four.example:11010'],
    })
    return jsonResponse({ status: true, saved: true, peer: 'udp://two.example:11010', peers: [
      'udp://one.example:11010', 'udp://two.example:11010', 'udp://three.example:11010', 'udp://four.example:11010',
    ], peerNames: { 'udp://one.example:11010': '家里节点', 'udp://two.example:11010': '备用节点二' }, boundPeers: ['udp://two.example:11010', 'udp://four.example:11010'] })
  })
  const pin = usePin((key) => key)
  assert.equal(await pin.saveRemoteCustomPeers([
    'udp://one.example:11010', 'udp://two.example:11010', 'udp://three.example:11010', 'udp://four.example:11010',
  ], ['udp://two.example:11010', 'udp://four.example:11010'], {
    'udp://one.example:11010': '家里节点',
    'udp://two.example:11010': '备用节点二',
  }), true)
  assert.deepEqual(pin.remoteConnect.value.savedPeers, [
    'udp://one.example:11010', 'udp://two.example:11010', 'udp://three.example:11010', 'udp://four.example:11010',
  ])
  assert.deepEqual(pin.remoteConnect.value.customPeers, ['udp://two.example:11010', 'udp://four.example:11010'])
  assert.deepEqual(pin.remoteConnect.value.peerNames, { 'udp://one.example:11010': '家里节点', 'udp://two.example:11010': '备用节点二' })
})

test('saving a pending stop keeps device permissions pending until the host confirms it', async (t) => {
  const pin = usePin((key) => key)
  pin.clients.value = [{ uuid: 'phone', remoteAccess: { enabled: true, pending: false } }]
  const state = { enabled: false, running: true, applyPending: true, code: 'apply_pending' }
  t.mock.method(globalThis, 'fetch', async () => jsonResponse({ saved: true, ...state }))
  assert.equal(await pin.saveRemoteCustomPeers([], [], {}, undefined, true), true)
  assert.equal(pin.remoteConnect.value.running, true)
  assert.equal(pin.remoteConnectMessage.value, 'connections.remote_access_applying')
  assert.equal(pin.remoteConnectMessageTone.value, 'warn')
  assert.deepEqual(pin.clients.value[0].remoteAccess, { enabled: true, pending: true })
  Object.assign(state, { running: false, applyPending: false, code: '' })
  assert.equal(await pin.saveRemoteCustomPeers([]), true)
  assert.equal(pin.remoteConnectMessage.value, '')
  assert.deepEqual(pin.clients.value[0].remoteAccess, { enabled: true, pending: false })
})

test('a startup override can reject a confirmed stop without clearing the current bindings', async (t) => {
  const pin = usePin((key) => key)
  const peers = ['udp://one.example:11010']
  pin.remoteConnect.value = { enabled: true, running: true, customPeers: peers }
  t.mock.method(globalThis, 'fetch', async () => jsonResponse({ saved: false, status: false, code: 'startup_override' }))
  assert.equal(await pin.saveRemoteCustomPeers([], [], {}, undefined, true), false)
  assert.equal(pin.remoteConnectMessage.value, 'connections.remote_access_switch_override')
  assert.deepEqual(pin.remoteConnect.value.customPeers, peers)
  assert.equal(pin.remoteConnect.value.running, true)
})

test('duplicate normalized peer addresses and display names are rejected before saving', async (t) => {
  let requests = 0
  t.mock.method(globalThis, 'fetch', async () => { requests += 1; return jsonResponse({ status: true }) })
  const pin = usePin((key) => key)
  assert.equal(await pin.saveRemoteCustomPeers(['示例.中国:11010', 'udp://xn--fsq092h.xn--fiqs8s:11010'], [], {}), false)
  assert.equal(await pin.saveRemoteCustomPeers(['udp://a.example:11010', 'udp://b.example:11010'], [], {
    'udp://a.example:11010': '同一名称',
    'udp://b.example:11010': '同一名称',
  }), false)
  assert.equal(await pin.saveRemoteCustomPeers(['udp://a.example:11010', 'udp://b.example:11010'], [], {
    'udp://a.example:11010': 'Home',
    'udp://b.example:11010': 'home',
  }), false)
  assert.equal(await pin.saveRemoteCustomPeers(['udp://a.example:11010'], [], {
    'udp://a.example:11010': '中'.repeat(49),
  }), false)
  assert.equal(requests, 0)
})

test('a client-list refresh loads all three saved peer addresses', async (t) => {
  t.mock.method(globalThis, 'fetch', async () => jsonResponse({
    status: true,
    named_certs: [],
    remoteConnect: {
      canApproveEnrollment: true,
      activeInviteId: '',
      enabled: false,
      running: false,
      runtimeStateKnown: true,
      runtimeAvailable: true,
      credentialsConfigured: true,
      customPeer: 'udp://node-one.example:11010',
      savedPeers: ['udp://node-one.example:11010', 'tcp://node-two.example:11010', 'udp://node-three.example:11010', 'udp://saved-four.example:11010'],
      customPeers: ['udp://node-one.example:11010', 'tcp://node-two.example:11010', 'udp://node-three.example:11010'],
    },
  }))
  const pin = usePin((key) => key)
  await pin.refreshClients()
  assert.equal(pin.remoteConnect.value.canApproveEnrollment, true)
  assert.equal(pin.remoteConnect.value.activeInviteId, '')
  assert.deepEqual(pin.remoteConnect.value.savedPeers, ['udp://node-one.example:11010', 'tcp://node-two.example:11010', 'udp://node-three.example:11010', 'udp://saved-four.example:11010'])
  assert.deepEqual(pin.remoteConnect.value.customPeers, ['udp://node-one.example:11010', 'tcp://node-two.example:11010', 'udp://node-three.example:11010'])
})

test('a temporary node allows startup without entering the saved list and a forced switch is read-only', async (t) => {
  const state = { enabled: false, credentialsConfigured: true, customPeers: [] }
  t.mock.method(globalThis, 'fetch', async () => jsonResponse({ status: true, named_certs: [], remoteConnect: state }))
  const pin = usePin()
  await pin.refreshClients()
  assert.equal(pin.remoteSwitchDisabled.value, true)
  state.peerOverridden = true
  await pin.refreshClients()
  assert.equal(pin.remoteSwitchDisabled.value, false)
  assert.equal(pin.remoteSwitchInfo.value, 'connections.remote_access_peer_override')
  assert.deepEqual(pin.remoteConnect.value.customPeers, [])
  state.enabledOverridden = true
  await pin.refreshClients()
  assert.equal(pin.remoteSwitchDisabled.value, true)
  assert.equal(pin.remoteSwitchInfo.value, 'connections.remote_access_switch_override')
})

test('enabling remote access without a custom peer keeps the required-URL message', async (t) => {
  t.mock.method(globalThis, 'fetch', async () => jsonResponse({ status: false, code: 'custom_peer_required' }))
  const pin = usePin((key) => key)

  assert.equal(await pin.setRemoteConnectEnabled(true), false)
  assert.equal(pin.remoteConnectMessage.value, 'connections.remote_custom_bind_required')
})

test('a saved global remote access change reports pending startup without reverting the switch', async (t) => {
  t.mock.method(globalThis, 'fetch', async (url, options) => {
    assert.equal(url, '/api/remote-connect/enabled')
    assert.deepEqual(JSON.parse(options.body), { enabled: true })
    return jsonResponse({ status: false, saved: true, enabled: true, running: false, applyPending: true, runtimeStateKnown: true, code: 'retry_pending' })
  })
  const pin = usePin((key) => key)

  assert.equal(await pin.setRemoteConnectEnabled(true), true)
  assert.equal(pin.remoteConnect.value.enabled, true)
  assert.equal(pin.remoteConnect.value.running, false)
  assert.equal(pin.remoteConnect.value.applyPending, true)
  assert.equal(pin.remoteConnectMessage.value, '')
})

test('missing credentials prevent the global remote access switch from changing', async (t) => {
  t.mock.method(globalThis, 'fetch', async () => jsonResponse({
    status: false,
    saved: false,
    enabled: false,
    code: 'credentials_required',
  }))
  const pin = usePin((key) => key)

  assert.equal(await pin.setRemoteConnectEnabled(true), false)
  assert.equal(pin.remoteConnect.value.enabled, false)
  assert.equal(pin.remoteConnectMessage.value, 'connections.remote_access_needs_credentials')
})

test('device remote access changes do not alter Sunshine pairing permission', async (t) => {
  t.mock.method(globalThis, 'fetch', async (url, options) => {
    assert.equal(url, '/api/clients/remote-access')
    assert.deepEqual(JSON.parse(options.body), { uuid: 'client-1', enabled: false })
    return jsonResponse({ status: true, saved: true, enabled: false, hostEnabled: true, running: true, applyPending: false, runtimeStateKnown: true })
  })
  const pin = usePin((key) => key)
  pin.clients.value = [{ uuid: 'client-1', enabled: false, remoteAccess: { enabled: true } }]

  assert.equal(await pin.setRemoteAccessEnabled('client-1', false), true)
  assert.deepEqual(pin.clients.value[0], { uuid: 'client-1', enabled: false, remoteAccess: { enabled: false, pending: false } })
})

test('removing a remote grant keeps the LAN pairing, local edits and other grants', async t => {
  const pin = usePin()
  const phone = { uuid: 'phone', name: 'Phone', enabled: true, remoteAccess: { enabled: false }, recentRemoteApproval: { requestId: 'old' } }
  const tablet = { uuid: 'tablet', remoteAccess: { enabled: true } }
  pin.clients.value = [phone, tablet]
  pin.startEdit('phone')
  pin.clients.value[0].name = 'Unsaved name'
  const requests = []
  t.mock.method(globalThis, 'fetch', async (url, options) => {
    requests.push([url, options.method, JSON.parse(options.body)])
    return jsonResponse({ status: true })
  })
  const first = pin.revokeRemoteAccess('phone')
  assert.equal(await pin.revokeRemoteAccess('phone'), false)
  assert.equal(await first, true)
  assert.deepEqual(requests, [['/api/clients/revoke-remote-access', 'POST', { uuid: 'phone' }]])
  assert.equal(pin.clients.value[0].name, 'Unsaved name')
  pin.cancelEdit('phone')
  assert.equal(pin.clients.value[0].enabled, true)
  assert.equal(pin.clients.value[0].remoteAccess, null)
  assert.equal(pin.clients.value[0].recentRemoteApproval, undefined)
  assert.equal(pin.clients.value[1].remoteAccess.enabled, true)
  assert.equal(pin.remoteConnectSaving.value, false)
})

test('a lost revoke reply is confirmed without replaying the POST or replacing local edits', async t => {
  const pin = usePin()
  pin.clients.value = [{ uuid: 'phone', name: 'Phone', remoteAccess: { enabled: true } }]
  pin.startEdit('phone')
  pin.clients.value[0].name = 'Draft'
  const calls = []
  t.mock.method(globalThis, 'fetch', async (url, options) => {
    calls.push([url, options.method || 'GET'])
    if (options.method === 'POST') throw new Error('lost reply')
    return jsonResponse({
      status: 'true', named_certs: [{ uuid: 'phone', name: 'Phone' }],
      remoteConnect: { grantsKnown: true, applyPending: false, canApproveEnrollment: false },
    })
  })
  assert.equal(await pin.revokeRemoteAccess('phone'), true)
  assert.deepEqual(calls, [['/api/clients/revoke-remote-access', 'POST'], ['/api/clients/list', 'GET']])
  assert.equal(pin.clients.value[0].name, 'Draft')
  assert.equal(pin.clients.value[0].remoteAccess, null)
})

test('an uncertain list, missing pairing or paused grant cannot confirm a revoke', async t => {
  const pin = usePin()
  pin.clients.value = [{ uuid: 'phone', remoteAccess: { enabled: true } }]
  let snapshot
  t.mock.method(globalThis, 'fetch', async (url, options) => {
    if (options.method === 'POST') throw new Error('lost reply')
    return jsonResponse(snapshot)
  })
  for (const [grantsKnown, applyPending, client] of [
    [false, false, { uuid: 'phone' }],
    [true, true, { uuid: 'phone' }],
    [true, false, { uuid: 'other' }],
    [true, false, { uuid: 'phone', remoteAccess: { enabled: false } }],
  ]) {
    snapshot = { status: true, named_certs: [client], remoteConnect: { grantsKnown, applyPending } }
    assert.equal(await pin.revokeRemoteAccess('phone'), false)
    assert.equal(pin.clients.value[0].remoteAccess.enabled, true)
  }
})

test('revoke failures keep the existing grant visible and release the device lock', async t => {
  const pin = usePin()
  pin.clients.value = [{ uuid: 'phone', remoteAccess: { enabled: true } }]
  t.mock.method(globalThis, 'fetch', async () => jsonResponse({ status: false, code: 'revoke_failed' }))
  assert.equal(await pin.revokeRemoteAccess('phone'), false)
  assert.equal(pin.clients.value[0].remoteAccess.enabled, true)
  assert.equal(pin.updating.value.has('phone'), false)
  assert.equal(pin.remoteConnectSaving.value, false)
})

test('a permission save supersedes an earlier poll and still accepts the next refresh', async (t) => {
  const pin = usePin()
  const oldList = Promise.withResolvers()
  const snapshot = (enabled) => jsonResponse({
    status: true, named_certs: [{ uuid: 'phone', remoteAccess: { enabled } }],
    remoteConnect: { enabled: true, running: true },
  })
  t.mock.method(globalThis, 'fetch', async () => snapshot(true))
  await pin.refreshClients()
  globalThis.fetch.mock.mockImplementationOnce(() => oldList.promise)
  const poll = pin.refreshClients()
  pin.startEdit('phone')
  globalThis.fetch.mock.mockImplementationOnce(() => jsonResponse({
    status: true, saved: true, enabled: false, hostEnabled: true, running: true,
  }))
  assert.equal(await pin.setRemoteAccessEnabled('phone', false), true)
  assert.equal(pin.loading.value, false)
  oldList.resolve(snapshot(true))
  assert.equal(await poll, false)
  assert.equal(pin.clients.value[0].remoteAccess.enabled, false)

  assert.equal(await pin.refreshClients(), true)
  assert.equal(pin.clients.value[0].remoteAccess.enabled, true)
  assert.equal(pin.loading.value, false)
})

test('a rejected permission write leaves the pending list refresh valid', async (t) => {
  const pin = usePin()
  const delayed = Promise.withResolvers()
  t.mock.method(globalThis, 'fetch', async (url) => url === '/api/clients/list'
    ? delayed.promise
    : jsonResponse({ status: false, saved: false, code: 'invalid_device_or_settings' }))
  const poll = pin.refreshClients()
  assert.equal(await pin.setRemoteAccessEnabled('phone', false), false)
  assert.equal(pin.loading.value, true)
  delayed.resolve(jsonResponse({
    status: true, named_certs: [{ uuid: 'phone', remoteAccess: { enabled: true } }],
    remoteConnect: { enabled: true },
  }))
  assert.equal(await poll, true)
  assert.equal(pin.clients.value[0].remoteAccess.enabled, true)
  assert.equal(pin.loading.value, false)
})

test('a device permission saved without host credentials stays visible and explains the host restriction', async (t) => {
  t.mock.method(globalThis, 'fetch', async () => jsonResponse({
    status: false,
    saved: true,
    enabled: false,
    running: false,
    applyPending: false,
    runtimeStateKnown: true,
    hostEnabled: false,
    runtimeAvailable: false,
    credentialsConfigured: false,
    code: 'credentials_required',
  }))
  const pin = usePin((key) => key)
  pin.clients.value = [{ uuid: 'client-1', remoteAccess: { enabled: true } }]

  assert.equal(await pin.setRemoteAccessEnabled('client-1', false), true)
  assert.deepEqual(pin.clients.value[0].remoteAccess, { enabled: false, pending: false })
  assert.equal(pin.remoteConnectMessage.value, 'connections.remote_access_needs_credentials')
  assert.equal(pin.remoteConnectMessageTone.value, 'warn')
})

test('a device permission change remains visibly pending while the previous runtime is still active', async (t) => {
  t.mock.method(globalThis, 'fetch', async (url, options) => {
    assert.equal(url, '/api/clients/remote-access')
    assert.deepEqual(JSON.parse(options.body), { uuid: 'client-1', enabled: false })
    return jsonResponse({
      status: false,
      saved: true,
      enabled: false,
      hostEnabled: true,
      running: true,
      applyPending: true,
      runtimeStateKnown: true,
      code: 'retry_pending',
    })
  })
  const pin = usePin((key) => key)
  pin.remoteConnect.value = { ...pin.remoteConnect.value, enabled: true, running: true }
  pin.clients.value = [{ uuid: 'client-1', remoteAccess: { enabled: true, pending: false } }]

  assert.equal(await pin.setRemoteAccessEnabled('client-1', false), true)
  assert.deepEqual(pin.clients.value[0].remoteAccess, { enabled: false, pending: true })
  assert.equal(pin.remoteConnect.value.enabled, true)
  assert.equal(pin.remoteConnect.value.running, true)
  assert.equal(pin.remoteConnect.value.applyPending, true)
  assert.equal(pin.remoteConnectMessage.value, '')
})

test('pairing permissions and names override stale per-device display configuration', async () => {
  const originalFetch = globalThis.fetch
  globalThis.fetch = async () => jsonResponse({ status: true, named_certs: [{ uuid: 'client-1', name: 'Renamed', enabled: false, streaming: false }] })
  try {
    const pin = usePin()
    pin.config.value = { clients: JSON.stringify([{ uuid: 'client-1', name: 'Old name', enabled: true, streaming: true, hdrProfile: 'display.icc' }]) }
    await pin.refreshClients()
    assert.equal(pin.clients.value[0].enabled, false)
    assert.equal(pin.clients.value[0].streaming, false)
    assert.equal(pin.clients.value[0].name, 'Renamed')
    assert.equal(pin.clients.value[0].hdrProfile, 'display.icc')
  } finally { globalThis.fetch = originalFetch }
})

test('paired client refresh keeps remote authorization separate from Sunshine pairing permission', async (t) => {
  t.mock.method(globalThis, 'fetch', async () => jsonResponse({
    status: true,
    named_certs: [{
      uuid: 'client-1',
      enabled: false,
      remoteAccess: { enabled: true },
    }],
  }))
  const pin = usePin()
  pin.config.value = { clients: '[]' }

  assert.equal(await pin.refreshClients(), true)
  assert.equal(pin.clients.value[0].enabled, false)
  assert.deepEqual(pin.clients.value[0].remoteAccess, { enabled: true, pending: false })
})

test('client permissions are not updated locally when the backend rejects the change', async () => {
  const originalFetch = globalThis.fetch
  globalThis.fetch = async (url, options) => {
    assert.equal(url, '/api/clients/update')
    assert.deepEqual(JSON.parse(options.body), { uuid: 'client-1', enabled: false })
    return jsonResponse({ status: false, error: 'Unable to persist' })
  }
  try {
    const pin = usePin()
    pin.clients.value = [{ uuid: 'client-1', enabled: true, streaming: true }]
    assert.equal(await pin.setClientEnabled('client-1', false), false)
    assert.equal(pin.clients.value[0].enabled, true)
    assert.equal(pin.clients.value[0].streaming, true)
    assert.equal(pin.updating.value.size, 0)
    assert.equal(pin.clientError.value, 'Unable to persist')
  } finally { globalThis.fetch = originalFetch }
})

test('disabling preserves the paired device and HDR configuration', async () => {
  const originalFetch = globalThis.fetch
  globalThis.fetch = async () => jsonResponse({ status: true, enabled: false })
  try {
    const pin = usePin()
    pin.clients.value = [{ uuid: 'client-1', enabled: true, streaming: true, hdrProfile: 'display.icc', hdrBrightnessMaxNits: 1200 }]
    assert.equal(await pin.setClientEnabled('client-1', false), true)
    assert.equal(pin.clients.value.length, 1)
    assert.equal(pin.clients.value[0].enabled, false)
    assert.equal(pin.clients.value[0].streaming, false)
    assert.equal(pin.clients.value[0].hdrProfile, 'display.icc')
    assert.equal(pin.clients.value[0].hdrBrightnessMaxNits, 1200)
  } finally { globalThis.fetch = originalFetch }
})

test('a saved permission is displayed even when remote access could not restart', async () => {
  const originalFetch = globalThis.fetch
  globalThis.fetch = async () => jsonResponse({
    status: false,
    permission_saved: true,
    enabled: false,
    error: 'Remote access could not restart',
  })
  try {
    const pin = usePin()
    pin.clients.value = [{ uuid: 'client-1', enabled: true, streaming: true }]
    assert.equal(await pin.setClientEnabled('client-1', false), false)
    assert.equal(pin.clients.value[0].enabled, false)
    assert.equal(pin.clients.value[0].streaming, false)
    assert.equal(pin.clientError.value, 'Remote access could not restart')
  } finally { globalThis.fetch = originalFetch }
})

test('saving display settings never serializes authorization or streaming status', async () => {
  const originalFetch = globalThis.fetch
  let stored
  globalThis.fetch = async (url, options) => {
    assert.equal(url, '/api/clients/list')
    stored = JSON.parse(JSON.parse(options.body).clients)
    return jsonResponse({ status: true })
  }
  try {
    const pin = usePin()
    pin.config.value = { clients: JSON.stringify([{ uuid: 'client-2', hdrProfile: 'other.icc', remoteAccess: { enabled: false } }]) }
    pin.clients.value = [{ uuid: 'client-1', name: 'Device', enabled: false, streaming: false, hdrProfile: 'display.icc',
      remoteEnrollment: { requestId: 'request-1' }, recentRemoteApproval: { requestId: 'old' }, remoteAccess: { enabled: true, pending: true } }]
    assert.equal(await pin.saveClient('client-1'), true)
    assert.deepEqual(stored, [
      { uuid: 'client-2', hdrProfile: 'other.icc' },
      { uuid: 'client-1', name: 'Device', hdrProfile: 'display.icc' },
    ])
    assert.deepEqual(pin.clients.value[0].remoteAccess, { enabled: true, pending: true })
  } finally { globalThis.fetch = originalFetch }
})

test('cancelling display edits cannot restore an old connection permission', () => {
  const pin = usePin()
  pin.clients.value = [{ uuid: 'client-1', name: 'Device', enabled: true, streaming: true }]
  pin.startEdit('client-1')
  pin.clients.value[0].name = 'Unsaved'
  pin.clients.value[0].enabled = false
  pin.clients.value[0].streaming = false
  pin.cancelEdit('client-1')
  assert.equal(pin.clients.value[0].name, 'Device')
  assert.equal(pin.clients.value[0].enabled, false)
  assert.equal(pin.clients.value[0].streaming, false)
})

test('formats runtime HDR luminance without exposing float noise', () => {
  assert.equal(formatHdrNits(701.9262084960938), '701.9')
  assert.equal(formatHdrNits(155.9835968017578), '156.0')
  assert.equal(formatHdrNits(0.0010000000474974513, 4, true), '0.001')
  assert.equal(formatHdrNits(0.0001, 4, true), '0.0001')
  assert.equal(formatHdrNits(Number.NaN), '—')
})

test('loads installed profiles from the authenticated Core endpoint', async () => {
  const originalFetch = globalThis.fetch
  const originalWindow = globalThis.window
  globalThis.window = {}
  globalThis.fetch = async (url) => {
    assert.equal(url, '/api/color-profiles')
    return jsonResponse({
      status: true,
      supported: true,
      profiles: ['display.icc', 'legacy.ICM', 'ignore.txt'],
    })
  }

  try {
    const pin = usePin()
    await pin.loadColorProfiles()
    assert.equal(pin.hasIccFileList.value, true)
    assert.deepEqual(pin.hdrProfileList.value, ['display.icc', 'legacy.ICM'])
  } finally {
    globalThis.fetch = originalFetch
    globalThis.window = originalWindow
  }
})

test('saveClient keeps the client editable when a 200 response reports failure', async () => {
  const originalFetch = globalThis.fetch
  globalThis.fetch = async () => jsonResponse({ status: 'false', error: 'rejected' })

  try {
    const pin = usePin()
    pin.config.value = { clients: '[]' }
    pin.clients.value = [{ uuid: 'client-1', name: 'Client', hdrProfile: 'display.icc' }]
    pin.startEdit('client-1')
    pin.clients.value[0].hdrProfile = 'edited.icc'

    assert.equal(await pin.saveClient('client-1'), false)
    assert.equal(pin.config.value.clients, '[]')
    assert.equal(pin.clientError.value, 'rejected')
    pin.cancelEdit('client-1')
    assert.equal(pin.clients.value[0].hdrProfile, 'display.icc')
  } finally {
    globalThis.fetch = originalFetch
  }
})

test('partial unpair-all failure retains LAN clients and clears revoked grants', async t => {
  const pin = usePin()
  pin.clients.value = [{ uuid: 'phone', remoteAccess: { enabled: true } }]
  t.mock.method(globalThis, 'fetch', async () => jsonResponse({ status: 'false', remote_revoked: 'true', error: 'save failed' }))
  assert.equal(await pin.unpairAll(), false)
  assert.deepEqual(pin.clients.value, [{ uuid: 'phone', remoteAccess: null }])
  assert.equal(pin.clientError.value, 'save failed')
})

test('unpair all preserves clients when a 200 response reports failure', async () => {
  const originalFetch = globalThis.fetch
  globalThis.fetch = async () => jsonResponse({ status: false, error: 'rejected' })

  try {
    const pin = usePin()
    pin.config.value = { clients: '[]' }
    pin.clients.value = [
      { uuid: 'client-1', name: 'First', hdrProfile: 'first.icc' },
      { uuid: 'client-2', name: 'Second', hdrProfile: 'second.icm' },
    ]
    assert.equal(await pin.unpairAll(), false)
    assert.equal(pin.clients.value.length, 2)
    assert.equal(pin.clientError.value, 'rejected')
  } finally {
    globalThis.fetch = originalFetch
  }
})

test('partial device saves keep the persisted name when cancelling unsaved display edits', async (t) => {
  for (const httpFailure of [false, true]) {
    await t.test(httpFailure ? 'HTTP error' : 'application error', async (t) => {
      t.mock.method(globalThis, 'fetch', async (url) => url === '/api/clients/rename'
        ? jsonResponse({ status: true })
        : jsonResponse({ status: false, error: 'Display settings rejected' }, { ok: !httpFailure, status: httpFailure ? 500 : 200 }))
      const pin = usePin((key, { error }) => `${key}: ${error}`)
      pin.config.value = { clients: '[]' }
      pin.clients.value = [{ uuid: 'client-1', name: 'Old name', hdrProfile: 'old.icc', enabled: true }]
      pin.startEdit('client-1')
      pin.clients.value[0].name = 'Saved name'
      pin.clients.value[0].hdrProfile = 'unsaved.icc'

      assert.equal(await pin.saveClient('client-1'), false)
      assert.equal(pin.clientError.value, 'connections.rename_partial: Display settings rejected')
      assert.equal(pin.clients.value[0].hdrProfile, 'unsaved.icc')
      assert.equal(pin.config.value.clients, '[]')
      pin.cancelEdit('client-1')
      assert.equal(pin.clients.value[0].name, 'Saved name')
      assert.equal(pin.clients.value[0].hdrProfile, 'old.icc')
      assert.equal(pin.clients.value[0].enabled, true)
      assert.equal(pin.saving.value, false)
    })
  }
})

test('retrying a partial device save preserves the draft and does not rename twice', async (t) => {
  let renames = 0
  let saves = 0
  t.mock.method(globalThis, 'fetch', async (url) => {
    if (url === '/api/clients/rename') { renames++; return jsonResponse({ status: true }) }
    return jsonResponse(++saves === 1 ? { status: false, error: 'Retry me' } : { status: true })
  })
  const pin = usePin()
  pin.config.value = { clients: '[]' }
  pin.clients.value = [{ uuid: 'client-1', name: 'Old name', hdrProfile: 'old.icc' }]
  pin.startEdit('client-1')
  pin.clients.value[0].name = 'Saved name'
  pin.clients.value[0].hdrProfile = 'draft.icc'
  assert.equal(await pin.saveClient('client-1'), false)
  assert.equal(await pin.saveClient('client-1'), true)
  assert.equal(renames, 1)
  assert.equal(pin.clientError.value, '')
  assert.equal(JSON.parse(pin.config.value.clients)[0].hdrProfile, 'draft.icc')
})

test('a failed rename leaves the original edit snapshot unchanged', async (t) => {
  t.mock.method(globalThis, 'fetch', async (url) => {
    assert.equal(url, '/api/clients/rename')
    return jsonResponse({ status: false, error: 'Rename rejected' })
  })
  const pin = usePin()
  pin.config.value = { clients: '[]' }
  pin.clients.value = [{ uuid: 'client-1', name: 'Old name', hdrProfile: 'old.icc' }]
  pin.startEdit('client-1')
  pin.clients.value[0].name = 'Unsaved name'
  assert.equal(await pin.saveClient('client-1'), false)
  assert.equal(pin.clientError.value, 'Rename rejected')
  pin.cancelEdit('client-1')
  assert.equal(pin.clients.value[0].name, 'Old name')
})

test('unpair all clears the authoritative list without restarting the host', async () => {
  const originalFetch = globalThis.fetch
  const requests = []
  globalThis.fetch = async (url) => {
    requests.push(url)
    if (url === '/api/clients/unpair-all') return jsonResponse({ status: true })
    assert.equal(url, '/api/clients/list')
    return jsonResponse({ status: true, named_certs: [] })
  }
  try {
    const pin = usePin()
    pin.clients.value = [{ uuid: 'client-1', name: 'Client' }]
    assert.equal(await pin.unpairAll(), true)
    assert.deepEqual(pin.clients.value, [])
    assert.deepEqual(requests, ['/api/clients/unpair-all', '/api/clients/list'])
  } finally {
    globalThis.fetch = originalFetch
  }
})

test('saveClient persists manual HDR brightness without runtime status', async () => {
  const originalFetch = globalThis.fetch
  let requestBody
  globalThis.fetch = async (_url, options) => {
    requestBody = JSON.parse(options.body)
    return jsonResponse({ status: true })
  }

  try {
    const pin = usePin()
    pin.config.value = { clients: '[]' }
    pin.clients.value = [{
      uuid: 'client-1',
      name: 'Client',
      hdrBrightnessMode: 'manual',
      hdrBrightnessMaxNits: 800,
      hdrBrightnessMinNits: 0.01,
      hdrBrightnessMaxFullFrameNits: 400,
      hdrBrightnessRuntime: { active: true, source: 'client_report' },
    }]

    assert.equal(await pin.saveClient('client-1'), true)
    const stored = JSON.parse(requestBody.clients)[0]
    assert.equal(stored.hdrBrightnessMode, 'manual')
    assert.equal(stored.hdrBrightnessMaxNits, 800)
    assert.equal(stored.hdrBrightnessRuntime, undefined)
  } finally {
    globalThis.fetch = originalFetch
  }
})

test('a rejected remote approval refreshes the list without approving its replacement', async () => {
  const originalFetch = globalThis.fetch
  const calls = []
  globalThis.fetch = async (url, options) => {
    calls.push(url)
    if (url === '/api/clients/approve-remote-enrollment') {
      assert.deepEqual(JSON.parse(options.body), { uuid: 'phone', request_id: 'expired' })
      return jsonResponse({ status: false })
    }
    return jsonResponse({
      status: true,
      named_certs: [{ uuid: 'phone', remoteEnrollment: { requestId: 'replacement' } }],
    })
  }
  try {
    const pin = usePin()
    assert.equal(await pin.approveRemoteEnrollment('phone', 'expired'), false)
    assert.deepEqual(calls, ['/api/clients/approve-remote-enrollment', '/api/clients/list'])
    assert.equal(pin.clients.value[0].remoteEnrollment.requestId, 'replacement')
  } finally { globalThis.fetch = originalFetch }
})

test('a truncated approval response checks the matching receipt without another POST', async t => {
  const pin = usePin()
  const calls = []
  t.mock.method(globalThis, 'fetch', async url => {
    calls.push(url)
    if (url.endsWith('/approve-remote-enrollment')) return new Response('{')
    return jsonResponse({
      status: true, remoteConnect: { enabled: true, canApproveEnrollment: true },
      named_certs: [{ uuid: 'phone', recentRemoteApproval: { requestId: 'one' } }],
    })
  })
  assert.equal(await pin.approveRemoteEnrollment('phone', 'one'), true)
  assert.deepEqual(calls, ['/api/clients/approve-remote-enrollment', '/api/clients/list'])
})

test('a busy host can confirm an earlier approval after the first recovery read', async t => {
  const pin = usePin()
  let posts = 0, reads = 0
  t.mock.method(globalThis, 'fetch', async url => {
    if (url === '/api/clients/approve-remote-enrollment') {
      posts++
      throw new Error('lost response')
    }
    const busy = ++reads === 1
    return jsonResponse({
      status: true,
      remoteConnect: { enabled: true, canApproveEnrollment: true, runtimeStateKnown: !busy, applyPending: busy },
      named_certs: [{ uuid: 'phone', recentRemoteApproval: busy ? undefined : { requestId: 'one' } }],
    })
  })
  assert.equal(await pin.approveRemoteEnrollment('phone', 'one'), true)
  assert.equal(posts, 1)
  assert.equal(reads, 2)
})

test('an ambiguous approval cannot infer success from another receipt or an existing grant', async t => {
  const pin = usePin()
  t.mock.method(globalThis, 'fetch', async url => {
    if (url.endsWith('/approve-remote-enrollment')) throw new Error('reply lost')
    return jsonResponse({
      status: true, remoteConnect: { enabled: true, canApproveEnrollment: true },
      named_certs: [
        { uuid: 'phone', remoteAccess: { enabled: true }, recentRemoteApproval: { requestId: 'different' } },
        { uuid: 'tablet', recentRemoteApproval: { requestId: 'first' } },
      ],
    })
  })
  assert.equal(await pin.approveRemoteEnrollment('phone', 'first'), null)
})

test('undo posts only the original approval and fails closed on errors', async () => {
  const originalFetch = globalThis.fetch
  const calls = []
  globalThis.fetch = async (url, options) => {
    if (url === '/api/clients/list') return jsonResponse({ status: true, named_certs: [] })
    calls.push([url, options.method, JSON.parse(options.body)])
    if (calls.length === 3) throw new Error('offline')
    return jsonResponse({ status: calls.length === 1 })
  }
  try {
    const pin = usePin()
    assert.equal(await pin.undoRemoteEnrollment('phone', 'first'), true)
    assert.equal(await pin.undoRemoteEnrollment('phone', 'stale'), false)
    assert.equal(await pin.undoRemoteEnrollment('phone', 'offline'), false)
    assert.deepEqual(calls, ['first', 'stale', 'offline'].map(request_id => [
      '/api/clients/undo-remote-enrollment', 'POST', { uuid: 'phone', request_id },
    ]))
  } finally { globalThis.fetch = originalFetch }
})

test('refreshClients merges runtime HDR status and initializes automatic defaults', async () => {
  const originalFetch = globalThis.fetch
  globalThis.fetch = async () => jsonResponse({
    status: 'true',
    named_certs: [{
      uuid: 'client-1',
      name: 'Client',
      hdrBrightnessRuntime: {
        active: true,
        source: 'client_report',
        maxNits: 1200,
        minNits: 0.005,
        maxFullFrameNits: 600,
      },
    }],
  })

  try {
    const pin = usePin()
    pin.config.value = { clients: '[]' }
    await pin.refreshClients()

    assert.equal(pin.clients.value[0].hdrBrightnessMode, 'auto')
    assert.equal(pin.clients.value[0].hdrBrightnessRuntime.source, 'client_report')
    assert.equal(pin.clients.value[0].hdrBrightnessRuntime.maxNits, 1200)
  } finally {
    globalThis.fetch = originalFetch
  }
})

test('the PIN form never posts without a confirmed request ID', async t => {
  const sent = []
  t.mock.method(globalThis, 'fetch', async (url, options) => {
    sent.push([url, JSON.parse(options.body)])
    return jsonResponse({ status: true })
  })
  const form = usePin()
  assert.equal(await form.pairClient('1234', 'TV', 'request-id'), true)
  assert.equal(await form.pairClient('1234', 'TV', 'remote-id', 'invite-id'), true)
  assert.equal(await form.pairClient('1234', 'TV', undefined, 'invite-id'), false)
  assert.equal(await form.pairClient('1234', 'TV'), false)
  assert.deepEqual(sent, [
    ['/api/pin', { pin: '1234', name: 'TV', id: 'request-id' }],
    ['/api/pin', { pin: '1234', name: 'TV', id: 'remote-id', approveInvite: 'invite-id' }],
  ])
})
