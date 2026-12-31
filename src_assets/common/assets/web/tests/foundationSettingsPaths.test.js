// SPDX-License-Identifier: GPL-3.0-only
import assert from 'node:assert/strict'
import { execFileSync } from 'node:child_process'
import { mkdtempSync, realpathSync, rmSync, symlinkSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { join, resolve } from 'node:path'
import test from 'node:test'
import { createServer } from 'vite'
import { foundationSettings } from '../../../../../scripts/vite/foundationSettings.js'
import { foundationUiAliases } from '../../../../../scripts/vite/foundationUi.js'

const dir = realpathSync(process.env.FOUNDATION_UI_DIR || resolve(import.meta.dirname, '../../../../../../ds5-ui-m3e'))
const expected = { control: 'switch', def: false, tier: 2 }

for (const linked of [false, true]) {
  test('foundation settings via ' + (linked ? 'directory link' : 'real directory'), async (t) => {
    let root = dir
    if (linked) {
      const tmp = mkdtempSync(join(tmpdir(), 'sunshine-ui-'))
      t.after(() => rmSync(tmp, { recursive: true, force: true }))
      root = join(tmp, 'ui')
      symlinkSync(dir, root, process.platform === 'win32' ? 'junction' : 'dir')
    }

    await t.test('Vite resolves the shared settings and search modules', async () => {
      const server = await createServer({
        configFile: false, logLevel: 'silent', server: { middlewareMode: true, hmr: false, watch: null },
        optimizeDeps: { noDiscovery: true }, resolve: { alias: foundationUiAliases(root) },
        plugins: [foundationSettings(root)],
      })
      try {
        const { SETTING_META } = await server.ssrLoadModule('foundation-ui/settings/index.js')
        const { buildIndex, search } = await server.ssrLoadModule('foundation-ui/search/index.js')
        const index = buildIndex([
          { id: 'mic', type: 'setting', title: 'Use the default input' },
          { id: 'reset', type: 'action', title: 'Restore default settings' },
        ])
        assert.deepEqual({ meta: SETTING_META.usb_mic_default_input, first: search(index, 'default settings').flat[0].id },
          { meta: expected, first: 'reset' })
      } finally {
        await server.close()
      }
    })

    await t.test('Node resolves metadata through the settings barrel', () => {
      // A fresh process per root keeps the module cache and registered hooks independent.
      const output = execFileSync(process.execPath, ['--input-type=module', '-e', `
        import './helpers/foundationUi.mjs'
        const { SETTING_META } = await import('foundation-ui/settings/index.js')
        console.log(JSON.stringify(SETTING_META.usb_mic_default_input ?? null))
      `], { cwd: import.meta.dirname, env: { ...process.env, FOUNDATION_UI_DIR: root }, encoding: 'utf8' })
      assert.deepEqual(JSON.parse(output), expected)
    })
  })
}
