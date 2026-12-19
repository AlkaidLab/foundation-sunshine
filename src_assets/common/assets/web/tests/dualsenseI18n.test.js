import assert from 'node:assert/strict'
import test from 'node:test'
import { localizedKeyLabel as sharedKeyLabel, localizedOptionLabel as sharedOptionLabel } from 'foundation-ui/settings/dualsenseLabels.js'
import { localizedKeyDescription, localizedKeyLabel, localizedOptionLabel } from '../config/dualsenseI18n.js'

test('the Back/Select mapping names the controller touchpad in Chinese and English', () => {
  const descriptor = { key: 'ds5.touchpad.backAsClick', label: 'Map Back/Select to gamepad touchpad click' }
  for (const locale of ['zh', 'zh_TW', 'zh-CN']) {
    assert.equal(localizedKeyLabel(descriptor, locale), 'Back/Select 用作手柄触摸板点击')
  }
  for (const locale of ['en', 'en_GB', 'de', undefined]) {
    assert.equal(localizedKeyLabel(descriptor, locale), 'Use Back/Select for controller touchpad clicks')
  }
})

test('the mapping description explains its global scope and both button actions', () => {
  const descriptor = { key: 'ds5.touchpad.backAsClick' }
  for (const locale of ['zh', 'en']) {
    const description = localizedKeyDescription(descriptor, locale)
    assert.match(description, /Back\/Select/)
    assert.match(description, /Create\/Share/)
    assert.match(description, locale === 'zh' ? /所有虚拟 DS5/ : /all virtual DS5/)
    assert.match(description, locale === 'zh' ? /游戏手柄触摸板点击/ : /controller touchpad click/)
  }
})

test('existing keys, unknown-key fallback and option labels retain the shared behavior', () => {
  const descriptors = [
    { key: 'ds5.touchpad.clickAction', label: 'Touchpad click action' },
    { key: 'ds5.future.setting', label: 'Future setting' },
  ]
  for (const locale of ['zh', 'en', undefined]) {
    for (const descriptor of descriptors) {
      assert.equal(localizedKeyLabel(descriptor, locale), sharedKeyLabel(descriptor, locale))
      assert.equal(localizedKeyDescription(descriptor, locale), '')
    }
  }
  assert.equal(localizedOptionLabel, sharedOptionLabel)
})
