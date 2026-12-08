import assert from 'node:assert/strict'
import { createRequire } from 'node:module'
import test, { after, before } from 'node:test'
import { startHarness } from './helpers/editorHarness.js'

const { reactive } = createRequire(import.meta.url)('vue')
const messages = {
  _common: { enabled: '启用', disabled: '禁用' },
  config: { hdr_luminance_analysis: '场景自适应 HDR', hdr_luminance_analysis_desc: '说明' },
}

let harness
let DisplayDeviceOptions

before(async () => {
  harness = await startHarness()
  DisplayDeviceOptions = (await harness.load('/configs/tabs/audiovideo/DisplayDeviceOptions.vue')).default
})

after(async () => { await harness?.close() })

test('a saved auto value appears disabled and can be changed by the user', async (t) => {
  const config = reactive({ hdr_luminance_analysis: 'auto' })
  const view = await harness.mount(DisplayDeviceOptions, { platform: 'windows', config }, {}, { messages })
  t.after(() => view.unmount())

  assert.equal(view.selected(view.radios('禁用')[0]), true)
  assert.equal(view.radios('自动（推荐）').length, 0)
  assert.equal(config.hdr_luminance_analysis, 'auto')

  await view.press(view.radios('启用')[0])
  assert.equal(config.hdr_luminance_analysis, 'on')
  assert.equal(view.selected(view.radios('启用')[0]), true)

  await view.press(view.radios('禁用')[0])
  assert.equal(config.hdr_luminance_analysis, 'off')
  assert.equal(view.selected(view.radios('禁用')[0]), true)
})

test('an explicitly enabled value remains enabled', async (t) => {
  const config = reactive({ hdr_luminance_analysis: 'on' })
  const view = await harness.mount(DisplayDeviceOptions, { platform: 'windows', config }, {}, { messages })
  t.after(() => view.unmount())

  assert.equal(view.selected(view.radios('启用')[0]), true)
  assert.equal(config.hdr_luminance_analysis, 'on')
})
