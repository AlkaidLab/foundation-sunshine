import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import test from 'node:test'
import { migrateLegacyAppearance } from '../utils/legacyAppearance.js'
import { PRODUCT_NAME } from '../config/resources.js'

const key = 'foundation-ui.appearance'
const imageKey = 'foundation-ui.appearance.image'
const image = 'data:image/png;base64,AA=='
const read = (path) => readFileSync(new URL(path, import.meta.url), 'utf8')
function storage(values) {
  return {
    getItem: (name) => values[name] ?? null,
    setItem: (name, value) => { values[name] = value },
  }
}

test('the WebUI registers the bundled pictures before the first theme component mounts', () => {
  const entry = read('../init.js')
  assert.ok(entry.includes("import { registerViviAssets } from 'foundation-ui/brand-assets'"))
  const register = entry.indexOf('registerViviAssets()')
  assert.ok(register >= 0 && register < entry.indexOf('app.mount('))
})

test('the caption, navigation rail and both diagnostic exports receive the product name', () => {
  assert.equal(PRODUCT_NAME, 'Foundation Sunshine')
  const shell = read('../views/WebShell.vue')
  assert.match(shell, /<MBrand [^>]*:name="PRODUCT_NAME"/)
  assert.match(shell, /<MScene [^>]*:brand-name="PRODUCT_NAME"/)
  assert.match(read('../views/Doctor.vue'), /<MDoctor\s+[^>]*:product="PRODUCT_NAME"/)
  assert.match(read('../views/Troubleshooting.vue'), /<MDiagnostics\s+[^>]*:product="PRODUCT_NAME"/)
})

test('migrates a legacy picture together with the mode, including partially migrated profiles', () => {
  for (const [prior, mode] of [[{ theme: 'light' }, 'light'], [{}, 'system'], [{ [key]: '{"mode":"dark"}', theme: 'light' }, 'dark'], [{ [imageKey]: image }, 'system']]) {
    const saved = storage({ customBackground: image, ...prior })
    migrateLegacyAppearance(saved)
    migrateLegacyAppearance(saved)
    assert.equal(saved.getItem(imageKey), image)
    assert.deepEqual(JSON.parse(saved.getItem(key)), { background: 'wallpaper', source: 'file', mode })
  }
})

test('preserves newer appearance choices and leaves fresh profiles at their defaults', () => {
  for (const values of [{}, { [key]: '{"source":"auto"}', customBackground: image }, { [key]: '{"mode":"dark"}', [imageKey]: 'newer', customBackground: image }]) {
    const before = { ...values }
    migrateLegacyAppearance(storage(values))
    assert.deepEqual(values, before)
  }
  const modeOnly = storage({ theme: 'light' })
  migrateLegacyAppearance(modeOnly)
  assert.deepEqual(JSON.parse(modeOnly.getItem(key)), { mode: 'light' })
})
