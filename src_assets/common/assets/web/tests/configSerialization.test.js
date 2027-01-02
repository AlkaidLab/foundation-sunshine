import test from 'node:test'
import assert from 'node:assert/strict'
import { resetBootstrapDataCache } from '../config/bootstrapData.js'

import {
  filterValidFps,
  normalizeBooleanValue,
  normalizeEnabledDisabledValue,
  normalizeExactEnabledValue,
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

test('boolean-like config values normalize to booleans for switch controls', () => {
  assert.equal(normalizeBooleanValue('true'), true)
  assert.equal(normalizeBooleanValue('enabled'), true)
  assert.equal(normalizeBooleanValue('1'), true)
  assert.equal(normalizeBooleanValue(true), true)
  assert.equal(normalizeBooleanValue('false'), false)
  assert.equal(normalizeBooleanValue('disabled'), false)
  assert.equal(normalizeBooleanValue('0'), false)
  assert.equal(normalizeBooleanValue(false), false)
  assert.equal(normalizeBooleanValue('on '), false)
  assert.equal(normalizeBooleanValue(''), '')
  assert.equal(normalizeBooleanValue(undefined), undefined)
})

test('settings the host turns on only by the exact word enabled keep every other value off', () => {
  assert.equal(normalizeExactEnabledValue('enabled'), 'enabled')
  assert.equal(normalizeExactEnabledValue('on'), 'disabled')
  assert.equal(normalizeExactEnabledValue('true'), 'disabled')
  assert.equal(normalizeExactEnabledValue('Enabled'), 'disabled')
  assert.equal(normalizeExactEnabledValue('disabled'), 'disabled')
  assert.equal(normalizeExactEnabledValue(''), 'disabled')
  assert.equal(normalizeExactEnabledValue(undefined), undefined)
})

test('a proxy bypass the host reads as off is saved as off and is not dropped as the default', async (t) => {
  const previousWindow = globalThis.window
  globalThis.window = { dispatchEvent() {} }
  t.after(() => {
    globalThis.window = previousWindow
    resetBootstrapDataCache()
  })
  let postedConfig = null
  t.mock.method(globalThis, 'fetch', async (url, options) => {
    if (options?.method === 'POST') {
      postedConfig = JSON.parse(options.body)
      return new Response(JSON.stringify({ status: true }), { status: 200 })
    }
    return new Response(JSON.stringify({ platform: 'windows', status: true, network_bypass_proxy: 'on', network_external_check: 'enabled' }), {
      status: 200,
    })
  })
  resetBootstrapDataCache()
  const state = useConfig()
  state.initTabs()
  await state.loadConfig()

  assert.equal(state.config.value.network_bypass_proxy, 'disabled')
  assert.equal(state.config.value.network_external_check, 'enabled')
  assert.equal(state.hasUnsavedChanges(), false)

  state.config.value.fec_percentage = 30
  assert.equal(await state.save(), true)
  assert.equal(postedConfig.network_bypass_proxy, 'disabled')
  assert.equal('network_external_check' in postedConfig, false)
})

test('toggling boolean switches back to initial values leaves no unsaved changes', async (t) => {
  const previousWindow = globalThis.window
  globalThis.window = { dispatchEvent() {} }
  t.after(() => {
    globalThis.window = previousWindow
    resetBootstrapDataCache()
  })
  const hostConfig = {
    platform: 'windows',
    status: true,
    notify_pre_releases: 'disabled',
    stop_on_last_video_session: 'false',
  }
  t.mock.method(globalThis, 'fetch', async () => new Response(JSON.stringify(hostConfig), { status: 200 }))
  resetBootstrapDataCache()
  const state = useConfig()
  state.initTabs()
  await state.loadConfig()

  assert.equal(state.config.value.launch_splash, true)
  assert.equal(state.config.value.notify_pre_releases, false)
  assert.equal(state.config.value.stop_on_last_video_session, false)
  assert.equal(state.config.value.stop_and_terminate_on_last_video_session, false)
  assert.equal(state.config.value.usb_wired_streaming_enabled, false)
  assert.equal(state.hasUnsavedChanges(), false)
  assert.deepEqual(state.changedEntries(), [])

  state.config.value.launch_splash = false
  state.config.value.notify_pre_releases = true
  state.config.value.stop_and_terminate_on_last_video_session = true
  assert.equal(state.hasUnsavedChanges(), true)

  state.config.value.launch_splash = true
  state.config.value.notify_pre_releases = false
  state.config.value.stop_and_terminate_on_last_video_session = false
  assert.equal(state.hasUnsavedChanges(), false)
  assert.deepEqual(state.changedEntries(), [])
})

test('DSCP defaults on, persists an opt-out and drops the key when re-enabled', async (t) => {
  const previousWindow = globalThis.window
  globalThis.window = { dispatchEvent() {} }
  t.after(() => {
    globalThis.window = previousWindow
    resetBootstrapDataCache()
  })
  let saved = {}
  t.mock.method(globalThis, 'fetch', async (url, options) => {
    assert.equal(url, '/api/config')
    if (options?.method === 'POST') saved = JSON.parse(options.body)
    return Response.json({ ...saved, platform: 'windows', status: true })
  })
  const state = useConfig()
  state.initTabs()
  resetBootstrapDataCache()
  await state.loadConfig()
  assert.equal(state.config.value.dscp_tagging, 'enabled')
  state.config.value.dscp_tagging = 'disabled'
  assert.equal(await state.save(), true)
  assert.equal(saved.dscp_tagging, 'disabled')
  resetBootstrapDataCache()
  await state.loadConfig()
  assert.equal(state.config.value.dscp_tagging, 'disabled')
  state.config.value.dscp_tagging = 'enabled'
  assert.equal(await state.save(), true)
  assert.equal('dscp_tagging' in saved, false)
})

test('VPE defaults off, loads boolean values, and survives settings save and reload', async (t) => {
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
  savedConfig.amd_vpe = true
  resetBootstrapDataCache()
  await state.loadConfig()
  assert.equal(state.config.value.amd_vpe, 'enabled')
  assert.equal(await state.save(), true)
  assert.equal(savedConfig.amd_vpe, 'enabled')
  state.config.value.amd_vpe = 'disabled'
  assert.equal(await state.save(), true)
  resetBootstrapDataCache()
  await state.loadConfig()
  assert.equal(state.config.value.amd_vpe, 'disabled')
})
