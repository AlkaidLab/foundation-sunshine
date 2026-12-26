import assert from 'node:assert/strict'
import test from 'node:test'
import { startHarness } from './helpers/editorHarness.js'
import { findAll } from './helpers/fakeDom.js'
import { h, ref } from 'vue'

test('encoder search focus opens the requested controls and leaves the configured encoder intact', async (t) => {
  const harness = await startHarness()
  t.after(async () => {
    await harness.close()
    setTimeout(() => process.exit(process.exitCode ?? 0), 800).unref()
  })
  const DisplayEncoding = (await harness.load('/configs/tabs/display/DisplayEncoding.vue')).default
  const config = { encoder: 'software' }
  const focus = ref('nvenc_twopass')
  const pageProps = { platform: 'windows', config, encoders: [{ id: 'sw' }, { id: 'nv' }] }
  const Page = () => h(DisplayEncoding, { ...pageProps, focus: focus.value })
  const rows = (page, key) => findAll(page.root, (node) => node.attrs['data-cfg'] === key).length
  const expander = (page) => {
    const buttons = findAll(page.root, (node) =>
      node.tagName === 'button' && /\bm-expander__head\b/.test(node.className || node.attrs.class || ''))
    assert.equal(buttons.length, 1, 'one advanced encoder expander')
    return buttons[0]
  }
  const expanded = (page) => expander(page).attrs['aria-expanded']

  const focused = await harness.mount(Page)
  try {
    assert.equal(rows(focused, 'nvenc_twopass'), 1)
    assert.equal(expanded(focused), 'true')
    await focused.press(expander(focused))
    assert.equal(expanded(focused), 'false')
    for (const value of ['', 'nvenc_twopass']) {
      focus.value = value
      await focused.settle()
      assert.equal(rows(focused, 'nvenc_twopass'), value ? 1 : 0)
      assert.equal(rows(focused, 'sw_preset'), value ? 0 : 1)
      assert.equal(expanded(focused), value ? 'true' : 'false')
    }
  } finally {
    focused.unmount()
  }
  for (const value of ['', 'unknown', 'nvenc_twopass']) {
    focus.value = value
    const remounted = await harness.mount(Page)
    try {
      assert.equal(rows(remounted, 'nvenc_twopass'), value === 'nvenc_twopass' ? 1 : 0)
      if (value === 'nvenc_twopass') assert.equal(expanded(remounted), 'true')
      assert.equal(config.encoder, 'software')
    } finally {
      remounted.unmount()
    }
  }
})
