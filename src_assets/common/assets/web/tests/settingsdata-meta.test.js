// SPDX-License-Identifier: GPL-3.0-only
// The checks of meta.test.js of foundation-ui that read this product's settings data (the search index and the label tables): they live here because the data does.
import assert from 'node:assert/strict'
import test from 'node:test'
import './helpers/foundationUi.mjs'
const { SEARCH_INDEX } = await import('../config/settingsData/index.js')
const { SETTING_META } = await import('../config/settingsData/hostSettings.js')
const { OWN_SAVE } = await import('../composables/settingsBinding.js')

test('each indexed setting has shared metadata unless its card handles saving itself', () => {
  for (const { id } of SEARCH_INDEX) {
    if (OWN_SAVE.has(id)) continue
    const meta = SETTING_META[id]
    assert.ok(meta, `missing shared metadata for ${id}`)
    assert.ok([1, 2, 3].includes(meta.tier), `invalid tier for ${id}`)
    assert.ok(meta.control, `missing control for ${id}`)
  }
})
