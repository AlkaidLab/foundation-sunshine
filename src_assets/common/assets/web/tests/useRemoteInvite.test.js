import test from 'node:test'
import assert from 'node:assert/strict'
import { Buffer } from 'node:buffer'
import { effectScope, nextTick } from 'vue'
import QRCode from 'qrcode'
import { usePin } from '../composables/usePin.js'
import { useRemoteInvite } from '../composables/useRemoteInvite.js'

const invite = { status: true, id: 'a'.repeat(64), link: 'moonlight://remote-connect#test', expires_at: Math.floor(Date.now() / 1000) + 300 }
const response = data => ({ ok: true, json: async () => data })

function setup(t, data = invite, handingOver) {
  const calls = []
  const scope = effectScope()
  t.after(() => scope.stop())
  const pin = usePin()
  const { remoteConnect } = pin
  remoteConnect.value = { canApproveEnrollment: true, enabled: true, running: true, runtimeStateKnown: true }
  const flow = scope.run(() => useRemoteInvite(key => key, assert.fail, pin, handingOver))
  t.mock.method(globalThis, 'fetch', async (url, options) => {
    calls.push([url, JSON.parse(options.body)])
    return response(data)
  })
  return { flow, calls, remoteConnect, pin, scope }
}

test('dense invitation codes have whole pixels per module at both display sizes', async t => {
  const link = 'moonlight://remote-connect#' + 'abcd1234'.repeat(90)
  const { flow } = setup(t, { ...invite, link })
  await flow.generate()
  const png = Buffer.from(flow.image.value.split(',')[1], 'base64')
  const modules = QRCode.create(link, { errorCorrectionLevel: 'L' }).modules.size + 8
  assert.equal(png.readUInt32BE(16), modules * 6)
  assert.equal(png.readUInt32BE(20), modules * 6)
})

test('a dismissed invitation revokes only its own public key', async t => {
  const { flow, calls } = setup(t)
  await flow.generate()
  assert.match(flow.image.value, /^data:image\/png;base64,/)
  assert.ok(flow.remaining.value > 0)
  flow.clear()
  assert.equal(flow.image.value, '')
  assert.deepEqual(calls, [['/api/remote-connect/invite', {}], ['/api/remote-connect/invite/cancel', { id: invite.id }]])
})

test('failed cancellation keeps a retry handle and another page recovers only the current host ID', async t => {
  const { flow, pin, scope } = setup(t)
  await flow.generate()
  const requests = []
  let active = invite.id
  let busy = false
  t.mock.method(globalThis, 'fetch', async (url, options) => {
    if (url === '/api/clients/list') return response({
      status: true, named_certs: [],
      remoteConnect: { enabled: true, running: true, canApproveEnrollment: true,
        runtimeStateKnown: !busy, activeInviteId: busy ? undefined : active },
    })
    assert.equal(url, '/api/remote-connect/invite/cancel')
    requests.push(JSON.parse(options.body).id)
    if (requests.length === 1) throw new Error('offline')
    if (requests.length === 2) return response({ status: false })
    active = ''
    return response({ status: true })
  })
  assert.equal(await flow.clear(), false)
  assert.equal(flow.image.value, '')
  assert.equal(pin.activeInviteId.value, invite.id)
  assert.equal(pin.inviteCancelFailed.value, true)
  scope.stop()
  const other = usePin()
  await other.refreshClients()
  assert.equal(other.activeInviteId.value, invite.id)
  assert.equal(await other.cancelRemoteInvite(other.activeInviteId.value), false)
  busy = true
  await other.refreshClients()
  assert.equal(other.activeInviteId.value, invite.id)
  assert.equal(other.inviteCancelFailed.value, true)
  busy = false
  assert.equal(await other.cancelRemoteInvite(other.activeInviteId.value), true)
  assert.equal(other.activeInviteId.value, '')
  assert.equal(other.inviteCancelFailed.value, false)
  assert.deepEqual(requests, [invite.id, invite.id, invite.id])
})

test('a pending cancellation only deduplicates requests for its own invitation', async t => {
  const { pin } = setup(t)
  const next = 'b'.repeat(64)
  const pending = new Map()
  const sent = []
  t.mock.method(globalThis, 'fetch', (url, options) => {
    assert.equal(url, '/api/remote-connect/invite/cancel')
    const { id } = JSON.parse(options.body)
    sent.push(id)
    return new Promise(resolve => pending.set(id, resolve))
  })
  pin.issuedInvite(invite.id)
  const first = pin.cancelRemoteInvite(invite.id)
  pin.issuedInvite(next)
  assert.equal(pin.cancellingInvite.value, false)
  const second = pin.cancelRemoteInvite(next)
  const duplicate = pin.cancelRemoteInvite(next)
  assert.deepEqual(sent, [invite.id, next])
  pending.get(invite.id)(response({ status: true }))
  await first
  assert.equal(pin.cancellingInvite.value, true)
  assert.equal(pin.activeInviteId.value, next)
  pending.get(next)(response({ status: false }))
  assert.deepEqual(await Promise.all([second, duplicate]), [false, false])
  assert.equal(pin.cancellingInvite.value, false)
  assert.equal(pin.inviteCancelFailed.value, true)
  const retry = pin.cancelRemoteInvite(next)
  pending.get(next)(response({ status: true }))
  assert.equal(await retry, true)
  assert.equal(pin.activeInviteId.value, '')
})

test('an old cancellation result cannot clear or mark a replacement invitation as failed', async t => {
  const { pin } = setup(t)
  pin.issuedInvite(invite.id)
  let finish
  t.mock.method(globalThis, 'fetch', () => new Promise(resolve => { finish = resolve }))
  const first = pin.cancelRemoteInvite(invite.id)
  const next = 'b'.repeat(64)
  pin.issuedInvite(next)
  finish(response({ status: true }))
  await first
  assert.equal(pin.activeInviteId.value, next)
  assert.equal(pin.inviteCancelFailed.value, false)
})

test('navigation preserves a live invite and only a matching host snapshot restores its QR', async t => {
  const unused = setup(t)
  await unused.flow.generate()
  const image = unused.flow.image.value
  unused.scope.stop()
  assert.equal(unused.calls.length, 1)
  const next = setup(t)
  next.pin.issuedInvite(invite.id)
  assert.equal(next.flow.resume(invite.id), null)
  next.remoteConnect.value = { ...next.remoteConnect.value, activeInviteId: invite.id }
  assert.deepEqual(next.flow.resume(invite.id), { submitted: false })
  assert.equal(next.flow.image.value, image)
  assert.equal(next.calls.length, 0)
  await next.flow.clear()
  assert.deepEqual(next.calls, [['/api/remote-connect/invite/cancel', { id: invite.id }]])
})

test('pausing after PIN acceptance saves the submission before the pending list refreshes', async t => {
  let submittedId = ''
  const { flow, remoteConnect } = setup(t, invite, id => id === submittedId)
  await flow.generate()
  remoteConnect.value = { ...remoteConnect.value, activeInviteId: invite.id }
  submittedId = invite.id
  flow.pause()
  assert.deepEqual(flow.resume(invite.id), { submitted: true })
  await flow.clear()
})

test('an ID-only invitation cannot inherit the previous invitation countdown', async t => {
  const { flow, pin, remoteConnect } = setup(t)
  await flow.generate()
  assert.ok(flow.remaining.value > 0)
  await flow.clear()
  const other = 'c'.repeat(64)
  pin.issuedInvite(other)
  remoteConnect.value = { ...remoteConnect.value, activeInviteId: other }
  assert.deepEqual(flow.resume(other), { submitted: false })
  assert.equal(flow.remaining.value, 0)
})

test('a submitted PIN resumes at approval, while a different public ID cannot recover the old QR', async t => {
  const inFlight = setup(t, invite, id => id === invite.id)
  await inFlight.flow.generate()
  inFlight.scope.stop()
  assert.equal(inFlight.flow.image.value, '')
  assert.equal(inFlight.pin.activeInviteId.value, invite.id)
  assert.equal(inFlight.calls.length, 1)
  const next = setup(t)
  next.pin.issuedInvite(invite.id)
  next.remoteConnect.value = { ...next.remoteConnect.value, activeInviteId: invite.id }
  assert.deepEqual(next.flow.resume(invite.id), { submitted: true })
  next.flow.pause()
  const other = 'b'.repeat(64)
  next.pin.issuedInvite(other)
  next.remoteConnect.value = { ...next.remoteConnect.value, activeInviteId: other }
  assert.equal(next.flow.resume(invite.id), null)
  assert.deepEqual(next.flow.resume(other), { submitted: false })
  assert.equal(next.flow.image.value, '')
  assert.equal(next.flow.inviteId.value, other)
  assert.equal(next.calls.length, 0)
})

test('a lost issuance response recovers only the host cancellation handle without generating a second QR', async t => {
  const pin = usePin()
  const messages = [], calls = []
  const scope = effectScope()
  t.after(() => scope.stop())
  const flow = scope.run(() => useRemoteInvite(key => key, text => messages.push(text), pin))
  t.mock.method(globalThis, 'fetch', async url => {
    calls.push(url)
    if (url === '/api/remote-connect/invite') throw new Error('lost response')
    return response({
      status: true, named_certs: [],
      remoteConnect: { enabled: true, running: true, canApproveEnrollment: true, activeInviteId: invite.id },
    })
  })
  await flow.generate()
  assert.deepEqual(messages, ['connections.remote_invite_error'])
  assert.equal(flow.image.value, '')
  assert.equal(flow.inviteId.value, '')
  assert.equal(pin.activeInviteId.value, invite.id)
  assert.deepEqual(calls, ['/api/remote-connect/invite', '/api/clients/list'])
})

test('Back during generation retains the result without reopening or issuing another invitation', async t => {
  const { flow, calls, remoteConnect } = setup(t)
  const pending = flow.generate()
  flow.pause()
  await pending
  assert.equal(flow.image.value, '')
  assert.equal(flow.loading.value, false)
  remoteConnect.value = { ...remoteConnect.value, activeInviteId: invite.id }
  assert.deepEqual(flow.resume(invite.id), { submitted: false })
  assert.match(flow.image.value, /^data:image\/png/)
  assert.deepEqual(calls, [['/api/remote-connect/invite', {}]])
  await flow.clear()
})

test('a late response cannot reopen a cancelled invitation', async t => {
  const { flow, calls } = setup(t)
  const pending = flow.generate()
  flow.clear()
  await pending
  assert.equal(flow.image.value, '')
  assert.equal(flow.loading.value, false)
  assert.deepEqual(calls.at(-1), ['/api/remote-connect/invite/cancel', { id: invite.id }])
})

test('a late invite whose cancellation fails stays reachable after dismissal', async t => {
  const { pin, flow } = setup(t)
  let finish
  t.mock.method(globalThis, 'fetch', async url => {
    if (url === '/api/remote-connect/invite') return new Promise(resolve => { finish = resolve })
    if (url === '/api/remote-connect/invite/cancel') return response({ status: false })
    return response({
      status: true, named_certs: [], remoteConnect: {
        canApproveEnrollment: true, enabled: true, running: true, activeInviteId: invite.id,
      },
    })
  })
  const pending = flow.generate()
  flow.clear()
  finish(response(invite))
  await pending
  assert.equal(flow.image.value, '')
  assert.equal(pin.activeInviteId.value, invite.id)
})

test('a busy enrollment keeps the QR code until the host retires its temporary grant', async t => {
  const { flow, calls, remoteConnect } = setup(t)
  await flow.generate()
  const running = { ...remoteConnect.value, activeInviteId: invite.id }
  remoteConnect.value = { ...running, runtimeStateKnown: false, running: false, applyPending: true, activeInviteId: undefined }
  await nextTick()
  assert.equal(flow.inviteId.value, invite.id)
  remoteConnect.value = running
  await nextTick()
  assert.ok(flow.image.value)
  remoteConnect.value = { ...running, activeInviteId: '' }
  await nextTick()
  assert.equal(flow.image.value, '')
  assert.equal(flow.inviteId.value, '')
  assert.equal(calls.length, 1)
})

test('submitting a PIN hides the invitation without cutting off the enrollment response', async t => {
  const { flow, calls } = setup(t)
  await flow.generate()
  flow.clear(false)
  flow.clear()
  assert.equal(flow.image.value, '')
  assert.equal(calls.length, 1)
})
