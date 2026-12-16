import assert from 'node:assert/strict'
import test from 'node:test'
import { displayResetNote, requestDisplayReset } from '../composables/displayReset.js'

for (const [http, data, expected] of [
  [200, { status: 'true' }, 'success'],
  [200, { status: 'false' }, 'error'],
  [200, { result: 'completed', status: true }, 'success'],
  [202, { result: 'pending', status: false }, 'pending'],
  [409, { result: 'busy', status: false }, 'busy'],
  [500, { result: 'failed', status: false }, 'error'],
  [200, {}, 'error'],
]) {
  test('display reset ' + http + ' ' + JSON.stringify(data) + ' reports ' + expected, async (t) => {
    const original = globalThis.fetch
    t.after(() => { globalThis.fetch = original })
    globalThis.fetch = async () => Response.json(data, { status: http })
    const result = await requestDisplayReset()
    assert.equal(result, expected)
    const note = displayResetNote(result, (key) => key)
    assert.equal(note.text, 'troubleshooting.reset_display_device_' + expected + '_windows')
    assert.equal(note.tone, ['success', 'pending'].includes(expected) ? 'info' : 'error')
  })
}
