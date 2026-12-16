import test from 'node:test'
import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { join, dirname } from 'node:path'
import { fileURLToPath } from 'node:url'

const WEB = join(dirname(fileURLToPath(import.meta.url)), '..')
const page = readFileSync(join(WEB, 'configs/tabs/display/DisplayOutput.vue'), 'utf8')

test('息屏串流就绪状态由统一的 computed 判定：虚拟显示器 + 仅使用此显示器 + 整屏捕获', () => {
  assert.match(page, /const exclusiveReady = computed\(\(\) => chosen\.value === 'virtual' && prepModel\.value === 'ensure_only_display' && \(props\.config\.capture_target \|\| 'display'\) === 'display'\)/)
})

test('一键配置不做二次确认，点击直接写入配置', () => {
  assert.doesNotMatch(page, /<MDialog[\s\S]*?息屏串流/)
  assert.match(page, /<MButton v-if="!screenoffReady" variant="tonal" size="s" @click="applyScreenoff">/)
  assert.ok(page.includes("const screenoffReady = computed(() => exclusiveReady.value && !privacyEnabled.value)"))
  assert.match(page, /props\.config\.vdd_privacy_screen = 'disabled'\r?\n  prepareExclusive\(\)/)
  assert.match(page, /const prepareExclusive = \(\) => \{\s*\n\s*chosen\.value = 'virtual'\s*\n\s*prepModel\.value = 'ensure_only_display'\s*\n\s*if \(\(props\.config\.capture_target \|\| 'display'\) !== 'display'\) captureTarget\.value = 'display'/)
})

test('卡片文案与状态随 screenoffReady 切换，已就绪时不再显示配置按钮', () => {
  assert.match(page, /screenoffReady \? t\('config\.screenoff_status_ready'\) : t\('config\.screenoff_status_todo'\)"/)
  assert.match(page, /<MInfo :text="t\('config\.screenoff_tip'\)" \/>/)
  assert.match(page, /<MButton v-if="!screenoffReady" variant="tonal" size="s" @click="applyScreenoff">/)
})

test('切换后弹出轻提示告知保存后生效', () => {
  assert.match(page, /:message="privacyEnabled \? t\('config\.vdd_privacy_applied'\) : t\('config\.screenoff_applied'\)"/)
  assert.match(page, /screenoffSnack\.value = true/)
})

test('不使用浏览器原生 alert/confirm', () => {
  assert.doesNotMatch(page, /\b(?:window\.)?(?:alert|confirm)\(/)
})

test('息屏串流的说明解释黑屏行为并指向自动结束串流', () => {
  const en = JSON.parse(readFileSync(join(WEB, 'public/assets/locale/en.json'), 'utf8'))
  const zh = JSON.parse(readFileSync(join(WEB, 'public/assets/locale/zh.json'), 'utf8'))
  assert.match(zh.config.screenoff_tip, /黑屏/)
  assert.match(zh.config.screenoff_tip, /退出串流后恢复/)
  assert.match(zh.config.screenoff_tip, /自动结束串流/)
  assert.match(en.config.screenoff_tip, /goes black/)
  assert.match(en.config.screenoff_tip, /Auto-end the stream/)
  assert.match(zh.config.screenoff_tip, /连接未建立时会自动恢复/)
  for (const locale of [en, zh]) assert.ok(locale.config.screenoff_tip.includes('Ctrl+Alt+Shift+Home'))
})

test('自动结束应用的提示区分首次连接失败和已连接客户端断开后的重连', () => {
  for (const lang of ['en', 'en_GB', 'en_US', 'zh', 'zh_TW']) {
    const { config } = JSON.parse(readFileSync(join(WEB, 'public/assets/locale', lang + '.json'), 'utf8'))
    const hint = config.stop_and_terminate_on_last_video_session_desc
    assert.match(hint, /failed initial connection|首次连|首次連/)
    assert.match(hint, /all retries fail|全部失败|全部失敗/)
  }
})

test('息屏串流的中英文文案齐全，旧组合提示与确认框键已移除', () => {
  const en = JSON.parse(readFileSync(join(WEB, 'public/assets/locale/en.json'), 'utf8'))
  const zh = JSON.parse(readFileSync(join(WEB, 'public/assets/locale/zh.json'), 'utf8'))
  const keys = ['screenoff_action', 'screenoff_applied', 'screenoff_card_title', 'screenoff_status_ready', 'screenoff_status_todo', 'screenoff_tip']
  for (const key of keys) assert.ok(en.config[key] && zh.config[key], 'missing config.' + key)
  for (const key of ['screenoff_combo_hint', 'screenoff_dialog_body', 'screenoff_dialog_cancel', 'screenoff_dialog_confirm', 'screenoff_dialog_prep', 'screenoff_dialog_risk', 'screenoff_dialog_title', 'screenoff_ready_text', 'screenoff_todo_text']) {
    assert.equal(en.config[key], undefined)
    assert.equal(zh.config[key], undefined)
  }
})

test('模板里的 displayTreeTexts 与计算属性不带多余 .value（模板自动解包，带上会在渲染时抛错）', () => {
  const template = page.slice(page.indexOf('<template>'))
  assert.doesNotMatch(template, /x\.value\./)
  assert.doesNotMatch(template, /prepModel\.value \}\}/)
})

test('the mask follows screen-off setup and only shows image controls when enabled', () => {
  const group = page.match(/<MGroup>\s*<CfgSwitch :config="config" k="vdd_privacy_screen"[\s\S]*?<\/MGroup>/)?.[0]
  assert.ok(group)
  assert.match(group, /k="vdd_privacy_screen" def="disabled"/)
  assert.match(group, /<MItem v-if="privacyEnabled" data-cfg="vdd_privacy_image"/)
  assert.match(group, /<label v-for="\[path, title\] in posters"/)
  assert.ok(group.includes('<img :src="`/${path}`"'))
  assert.match(group, /<input v-model="posterPath" type="radio"[^>]+:value="path"/)
  assert.match(group, /<MValueDialog v-if="privacyEnabled" v-model="customPath" v-model:open="pathDialog"/)
  assert.ok(page.indexOf('icon="dark_mode"') < page.indexOf(group))
})

test('the Web UI preview route serves exactly the packaged Windows poster presets', () => {
  const presets = [...page.matchAll(/\['(privacy-screen\/[^']+\.jpg)', '(vdd_privacy_[^']+)'\]/g)]
  assert.deepEqual(presets.map(([, path]) => path), [
    'privacy-screen/sunrise.jpg',
    'privacy-screen/night-shift.jpg',
    'privacy-screen/paper-plane.jpg',
    'privacy-screen/do-not-disturb/door-hanger.jpg',
    'privacy-screen/do-not-disturb/pixel-den.jpg',
    'privacy-screen/do-not-disturb/arcade-comic.jpg',
    'privacy-screen/minimal/soft-gold.jpg',
    'privacy-screen/minimal/pine-mist.jpg',
    'privacy-screen/minimal/dawn-arc.jpg',
  ])
  const en = JSON.parse(readFileSync(join(WEB, 'public/assets/locale/en.json'), 'utf8'))
  const zh = JSON.parse(readFileSync(join(WEB, 'public/assets/locale/zh.json'), 'utf8'))
  const routes = readFileSync(join(WEB, '../../../../src/confighttp/assets.cpp'), 'utf8')
  const previewRoute = routes.match(/server\.resource\[R"\(([^\r\n]+)\)"\]\["GET"\] = getPrivacyPoster;/)?.[1]
  assert.ok(previewRoute)
  const preview = new RegExp(previewRoute)
  for (const [, path, key] of presets) {
    const image = readFileSync(join(WEB, '../../../windows/assets', path))
    assert.deepEqual([...image.subarray(0, 3)], [0xff, 0xd8, 0xff], path)
    assert.equal(preview.exec('/' + path)?.[1], path)
    assert.ok(en.config[key] && zh.config[key], key)
  }
  for (const path of ['custom.jpg', '../sunrise.jpg', 'C:/Pictures/private.jpg', 'sunrise.jpg:secret']) {
    assert.equal(preview.test('/privacy-screen/' + path), false, path)
  }
})
