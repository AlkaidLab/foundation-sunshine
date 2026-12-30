import test from 'node:test'
import assert from 'node:assert/strict'
import { navigatePin, nextPinKey, pairingPadAction } from '../utils/pinNavigation.js'
import { approvalsForInvite, pairingSource, brightnessErrors, canSaveDevice, canSubmitPairing, clientState, invitePrerequisite, pinTarget, requestsForInvite } from '../utils/pairing.js'

test('remote invitation guidance follows saved nodes, bindings and the service state', () => {
  const state = { canApproveEnrollment: true, credentialsConfigured: true, runtimeStateKnown: true, enabled: false }
  assert.equal(invitePrerequisite(state, false).reason, 'remote_access_unavailable')
  assert.equal(invitePrerequisite(state, true).step, 1)
  state.savedPeers = ['node']
  assert.equal(invitePrerequisite(state, true).step, 2)
  state.customPeers = ['node']
  assert.equal(invitePrerequisite(state, true).step, 3)
  assert.equal(invitePrerequisite({ ...state, enabledOverridden: true }, true).reason, 'remote_access_switch_override')
  state.enabled = true
  assert.equal(invitePrerequisite(state, true).reason, 'remote_access_starting')
  state.running = true
  assert.equal(invitePrerequisite(state, true), null)
  assert.equal(invitePrerequisite({ ...state, customPeers: [], peerOverridden: true }, true), null)
  assert.equal(invitePrerequisite({ ...state, applyPending: true }, true).reason, 'remote_service_applying')
  assert.equal(invitePrerequisite({ ...state, canApproveEnrollment: false }, true).reason, 'remote_invite_panel_only')
})

const fields = [{ key: 'peak', min: 1, max: 10000 }, { key: 'min', min: 0, max: 100 }]

test('pairing needs a full numeric PIN and a non-blank name', () => {
  assert.equal(canSubmitPairing('1234', 'Phone'), true)
  assert.equal(canSubmitPairing('123', 'Phone'), false)
  assert.equal(canSubmitPairing('12a4', 'Phone'), false)
  assert.equal(canSubmitPairing('1234', '   '), false)
  assert.equal(canSubmitPairing('1234', undefined), false)
  assert.equal(canSubmitPairing('123456', 'x', 6), true)
})

test('client state: disabled wins over streaming, streaming over allowed', () => {
  assert.equal(clientState({ enabled: false, streaming: true }), 'disabled')
  assert.equal(clientState({ enabled: true, streaming: true }), 'streaming')
  assert.equal(clientState({ enabled: true }), 'allowed')
  assert.equal(clientState({}), 'allowed')
})

test('brightness fields are checked only in manual mode', () => {
  assert.deepEqual(brightnessErrors({ hdrBrightnessMode: 'auto', peak: 99999 }, fields), [])
  assert.deepEqual(brightnessErrors({ hdrBrightnessMode: 'manual', peak: 1000, min: 0.001 }, fields), [])
  assert.deepEqual(brightnessErrors({ hdrBrightnessMode: 'manual', peak: 0, min: 500 }, fields), ['peak', 'min'])
  assert.deepEqual(brightnessErrors({ hdrBrightnessMode: 'manual', peak: '', min: 1 }, fields), ['peak'])
})

test('device settings can be saved with a name and valid fields', () => {
  assert.equal(canSaveDevice({ name: 'A', hdrBrightnessMode: 'auto' }, fields), true)
  assert.equal(canSaveDevice({ name: ' ', hdrBrightnessMode: 'auto' }, fields), false)
  assert.equal(canSaveDevice({ name: 'A', hdrBrightnessMode: 'manual', peak: 0, min: 0 }, fields), false)
  assert.equal(canSaveDevice(null, fields), false)
})

test('connection details distinguish a LAN, a remote provider and an invitation without guessing', () => {
  const t = key => key.split('pin_source_')[1]
  const ip = '192.168.5.7'
  assert.equal(pairingSource({ kind: 'lan', ip }, t), 'lan · ' + ip)
  assert.equal(pairingSource({ kind: 'overlay', provider: 'EasyTier', invited: true, ip }, t), 'invite · EasyTier · virtual_ip ' + ip)
  assert.equal(pairingSource({ kind: 'overlay', provider: 'Another' }, t), 'overlay · Another')
  assert.equal(pairingSource({ kind: 'other', provider: 'EasyTier', ip }, t), 'unknown · ' + ip)
  assert.equal(pairingSource(undefined, t), 'unknown')
})

test('an invitation only lists approvals for its own ID, even for identical names and IPs', () => {
  const clients = [undefined, 'old', 'current'].map(inviteId => ({
    name: 'Phone', remoteEnrollment: { inviteId, source: { ip: '192.168.5.7' } },
  }))
  assert.deepEqual(approvalsForInvite(clients, 'current'), [clients[2]])
  assert.deepEqual(approvalsForInvite(clients, ''), [])
})

test('identical device names do not select another request or another invitation', () => {
  const lan = { id: 'first', device_name: 'TV' }
  const remote = { id: 'second', device_name: 'TV', invite_id: 'current' }
  const stale = { id: 'stale', device_name: 'TV', invite_id: 'old' }
  const list = [lan, stale, remote]
  assert.equal(pinTarget(list, ''), null)
  assert.equal(pinTarget(list, remote.id), remote)
  assert.equal(pinTarget(requestsForInvite(list, 'current'), ''), remote)
  assert.equal(pinTarget(requestsForInvite(list, 'new'), ''), null)
  assert.equal(pinTarget([lan, stale], remote.id), null)
  assert.equal(pinTarget([lan], remote.id), null)
  assert.equal(pinTarget([lan], '', true), null)
  assert.equal(pinTarget([lan, remote], lan.id), lan)
})

test('directional PIN navigation skips disabled delete and the empty keypad cell', () => {
  assert.equal(nextPinKey(0, 'ArrowRight', false), 1)
  assert.equal(nextPinKey(2, 'ArrowRight', false), 2)
  assert.equal(nextPinKey(5, 'ArrowDown', true), 8)
  assert.equal(nextPinKey(8, 'ArrowDown', true), 10)
  assert.equal(nextPinKey(6, 'ArrowDown', false), 10)
  assert.equal(nextPinKey(6, 'ArrowDown', true), 9)
  assert.equal(nextPinKey(10, 'ArrowLeft', false), 10)
  assert.equal(nextPinKey(10, 'ArrowUp', true), 7)
})

test('vertical navigation treats the name field and its nested input as one stop', () => {
  let focused
  const control = name => ({
    focus() { focused = name },
    getClientRects: () => [1],
    classList: { contains: cls => name === 'field' && cls === 'm-field' },
    closest: () => null,
    contains: () => false,
  })
  const input = control('input')
  const field = { ...control('field'), contains: el => el === input, querySelector: () => input }
  const before = control('before')
  const after = control('after')
  const currentTarget = { querySelectorAll: selector => selector === '.m-pin__key' ? [] : [before, field, after] }
  const move = (target, key) => navigatePin({ currentTarget, target, key, preventDefault() {} })
  move(input, 'ArrowDown')
  assert.equal(focused, 'after')
  move(input, 'ArrowUp')
  assert.equal(focused, 'before')
  move(before, 'ArrowDown')
  assert.equal(focused, 'input')
  move(control('outside'), 'ArrowDown')
  assert.equal(focused, 'input')
  field.querySelector = () => null
  move(after, 'ArrowUp')
  assert.equal(focused, 'field')
})

test('D-pad overrides stick drift and a held stick must return toward centre', () => {
  const pad = { axes: [0.8, -0.4], buttons: [] }
  assert.equal(pairingPadAction(pad), 'ArrowRight')
  pad.axes = [0.45, 0]
  assert.equal(pairingPadAction(pad, 'ArrowRight'), 'ArrowRight')
  assert.equal(pairingPadAction(pad), null)
  pad.buttons[12] = { pressed: true }
  assert.equal(pairingPadAction(pad), 'ArrowUp')
  pad.buttons[0] = { pressed: true }
  assert.equal(pairingPadAction(pad), 'press')
  pad.buttons[1] = { pressed: true }
  assert.equal(pairingPadAction(pad), 'cancel')
})
