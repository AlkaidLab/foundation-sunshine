import test from 'node:test'
import assert from 'node:assert/strict'
import { resetBootstrapDataCache } from '../config/bootstrapData.js'

import {
  filterValidFps,
  normalizeEnabledDisabledValue,
  parseResolutions,
  parseHevcGopSize,
  serializeFps,
  serializeResolutions,
  useConfig,
} from '../composables/useConfig.js'

test('resolution config round-trips Sunshine bracket syntax', () => {
  const parsed = parseResolutions('[1280x720,1920x1080]')

  assert.deepEqual(parsed, ['1280x720', '1920x1080'])
  assert.equal(serializeResolutions(parsed), '[1280x720,1920x1080]')
})

test('HEVC GOP preserves driver default and explicit on-demand zero', () => {
  for (const value of [-1, '-1', 0, '0', 60, '60', 1000, '1000']) {
    assert.equal(parseHevcGopSize(value), Number(value))
  }
  for (const value of [undefined, null, '', ' ', true, -2, 1001, 1.5, '1.5', '60frames', NaN, Infinity]) {
    assert.equal(parseHevcGopSize(value), undefined)
  }
})

test('invalid GOP reports an error across tabs and prevents save/apply requests', async (t) => {
  const fetch = t.mock.method(globalThis, 'fetch', () => {
    throw new Error('Invalid configuration must not reach the API')
  })
  const state = useConfig()
  state.currentTab.value = 'network'
  for (const value of ['', 1001, 1.5]) {
    state.config.value = { amd_hevc_gop_size: value }
    assert.equal(await state.save(), false)
    assert.equal(state.validationError.value, 'config.amd_hevc_gop_size_desc')
    await state.apply()
    assert.equal(state.restarted.value, false)
    assert.equal(state.saved.value, false)
  }
  assert.equal(fetch.mock.callCount(), 0)
})

test('parseResolutions falls back to an empty array for invalid input', () => {
  assert.deepEqual(parseResolutions('not valid json'), [])
  assert.deepEqual(parseResolutions(''), [])
})

test('fps config removes invalid values before serialization', () => {
  const valid = filterValidFps(['24', '30', 60, '500', 501])

  assert.deepEqual(valid, ['30', 60, '500'])
  assert.equal(serializeFps(valid), '[30,60,500]')
})

test('boolean-like config values normalize to enabled and disabled select values', () => {
  assert.equal(normalizeEnabledDisabledValue('true'), 'enabled')
  assert.equal(normalizeEnabledDisabledValue('YES'), 'enabled')
  assert.equal(normalizeEnabledDisabledValue('1'), 'enabled')
  assert.equal(normalizeEnabledDisabledValue(true), 'enabled')
  assert.equal(normalizeEnabledDisabledValue('false'), 'disabled')
  assert.equal(normalizeEnabledDisabledValue('off'), 'disabled')
  assert.equal(normalizeEnabledDisabledValue('0'), 'disabled')
  assert.equal(normalizeEnabledDisabledValue(false), 'disabled')
  assert.equal(normalizeEnabledDisabledValue(''), '')
  assert.equal(normalizeEnabledDisabledValue(undefined), undefined)
})

test('VPE and PyroWave switches load defaults and preserve explicit choices across saves', async (t) => {
  const previousWindow = globalThis.window
  globalThis.window = { dispatchEvent() {} }
  t.after(() => {
    globalThis.window = previousWindow
    resetBootstrapDataCache()
  })
  let savedConfig = { platform: 'windows', status: true }
  t.mock.method(globalThis, 'fetch', async (url, options) => {
    assert.equal(url, '/api/config')
    if (options?.method === 'POST') {
      savedConfig = { ...JSON.parse(options.body), platform: 'windows', status: true }
      return new Response(JSON.stringify({ status: true }), { status: 200 })
    }
    return new Response(JSON.stringify(savedConfig), { status: 200 })
  })
  resetBootstrapDataCache()
  const state = useConfig()
  state.initTabs()
  await state.loadConfig()
  assert.equal(state.config.value.amd_vpe, 'disabled')
  assert.equal(state.config.value.pyrowave_progressive, 'enabled')
  savedConfig.amd_vpe = true
  savedConfig.pyrowave_progressive = false
  resetBootstrapDataCache()
  await state.loadConfig()
  assert.equal(state.config.value.amd_vpe, 'enabled')
  assert.equal(state.config.value.pyrowave_progressive, 'disabled')
  assert.equal(await state.save(), true)
  assert.equal(savedConfig.amd_vpe, 'enabled')
  assert.equal(savedConfig.pyrowave_progressive, 'disabled')
  state.config.value.amd_vpe = 'disabled'
  assert.equal(await state.save(), true)
  resetBootstrapDataCache()
  await state.loadConfig()
  assert.equal(state.config.value.amd_vpe, 'disabled')
  assert.equal(state.config.value.pyrowave_progressive, 'disabled')
})
