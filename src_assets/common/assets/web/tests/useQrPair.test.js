import test from 'node:test'
import assert from 'node:assert/strict'
import { effectScope } from 'vue'
import { useQrPair } from '../composables/useQrPair.js'

test('closing while QR generation is pending keeps the next opening empty', async t => {
  const scope = effectScope()
  t.after(() => scope.stop())
  const calls = []
  let finish
  t.mock.method(globalThis, 'fetch', async (url, options) => {
    calls.push([url, options.method])
    if (url === '/api/qr-pair/cancel') return Response.json({ status: true })
    return new Promise(resolve => { finish = resolve })
  })
  const qr = scope.run(() => useQrPair())
  assert.deepEqual(calls, [])
  const pending = qr.generateQrCode()
  await qr.cancelQrCode()
  finish(Response.json({ status: true, pin: '1234', url: 'moonlight://pair?pin=1234', expires_in: 120 }))
  await pending
  assert.deepEqual(calls, [['/api/qr-pair', 'POST'], ['/api/qr-pair/cancel', 'POST']])
  assert.equal(qr.qrActive.value, false)
  assert.equal(qr.qrLoading.value, false)
  assert.equal(qr.qrPin.value, '')
  assert.equal(qr.qrDataUrl.value, '')
})
