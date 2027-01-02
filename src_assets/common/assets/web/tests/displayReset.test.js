import test from 'node:test'
import assert from 'node:assert/strict'
import { displayResetMessage, resetDisplay } from '../utils/displayReset.js'

test('a queued display reset is neither a completed reset nor a failure', async (t) => {
  const cases = [
    [{ pending: 'true', status: 'false' }, 'pending'],
    [{ pending: true, status: true }, 'pending'],
    [{ pending: 'false', status: 'true' }, 'success'],
    [{ status: true }, 'success'],
    [{ status: 'false' }, 'error'],
    [{}, 'error'],
  ]
  let body
  t.mock.method(globalThis, 'fetch', async (url, { method }) => {
    assert.equal(url, '/api/reset-display-device-persistence')
    assert.equal(method, 'POST')
    return Response.json(body)
  })
  for (const [data, expected] of cases) {
    body = data
    const result = await resetDisplay()
    assert.equal(result, expected)
    assert.equal(displayResetMessage[result], `troubleshooting.reset_display_device_${expected}_windows`)
  }
})

test('a failed HTTP request cannot report a successful reset', async (t) => {
  t.mock.method(globalThis, 'fetch', async () => Response.json({ status: true }, { status: 503 }))
  assert.equal(await resetDisplay(), 'error')
})
