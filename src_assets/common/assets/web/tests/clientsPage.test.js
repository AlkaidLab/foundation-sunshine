import './helpers/foundationUi.mjs'
import test from 'node:test'
import assert from 'node:assert/strict'
import fs from 'node:fs'
import path from 'node:path'
import { fileURLToPath } from 'node:url'

const web = path.join(path.dirname(fileURLToPath(import.meta.url)), '..')
const read = (p) => fs.readFileSync(path.join(web, p), 'utf8')
const page = read('views/Pin.vue')
const locales = Object.fromEntries(fs.readdirSync(path.join(web, 'public/assets/locale')).filter((f) => f.endsWith('.json')).map((f) => [f.replace(/\.json$/, ''), JSON.parse(read(`public/assets/locale/${f}`))]))

const NEW_KEYS = ['stopped', 'restore', 'unpair_named', 'sheet_stopped', 'disable_row', 'disable_action', 'disable_row_text', 'unpair', 'unpair_row_text', 'disable_title', 'disable_body', 'disable_how', 'unpair_title', 'unpair_body', 'unpair_all_title', 'unpair_all_body', 'restored', 'stopped_note']
const remoteKeys = Object.keys(locales.en.connections).filter((key) => key.startsWith('remote_'))
const OBSOLETE_KEYS = ['disabled', 'allow_device', 'blocked', 'allowed', 'disable_disconnect', 'disable_note', 'unpair_device', 'confirm_unpair']

test('paired rows keep their pairing actions; remote access has a separate switch in device settings', () => {
  const cards = page.slice(page.indexOf('<div class="pin-pairing">'), page.indexOf('<MSection v-if="pendingApprovals.length"'))
  assert.equal((cards.match(/<MPromo/g) || []).length, 3, 'PIN, QR, and remote connection are peer entry cards')
  assert.match(page, /<template #trail><MButton v-if="remoteConnect\.canApproveEnrollment"[^>]*@click="requestRemoteApproval\(client\)"/, 'remote enrollment is approved only where the host accepts it')
  assert.match(page, /<MFooter v-if="!remoteConnect\.canApproveEnrollment">\{\{ \$t\('connections\.remote_enrollment_panel_only'\) \}\}<\/MFooter>/, 'a remote Web UI is told where to approve')
  assert.match(cards, /connections\.remote_stream_cta[\s\S]*remoteConnectSummary[\s\S]*openRemotePage/)
  assert.doesNotMatch(page, /<MSection v-if="remoteConnectLoaded"/, 'host settings live behind the remote connection card')

  const pairedList = page.slice(page.indexOf(`<MSection :title="$t('connections.paired')"`), page.indexOf('<MGroup class="pin-net">'))
  assert.doesNotMatch(pairedList, /MSwitch|pin-row__switch|requestToggle/)
  assert.match(pairedList, /<MIconButton v-if="client\.remoteAccess" class="pin-row__remote" icon="hub"[^>]*connections\.remote_device_revoke[^>]*@click="requestRemoteRevoke\(client\)"[\s\S]*class="pin-row__unpair"/)
  assert.match(page, /<button type="button" class="pin-row__unpair"[^>]*:aria-label="\$t\('connections\.unpair_named', \{ name: client\.name \}\)"[^>]*:data-tip="\$t\('connections\.unpair_named', \{ name: client\.name \}\)"[^>]*@click="requestUnpair\(client\)"><MIcon name="link_off" \/><\/button>/)
  assert.match(page, /<i class="m-split-item__divider"[^>]*\/>\s*<button type="button" class="m-split-item__gear"/, 'the red button and the gear are two controls with a divider between them')
  assert.match(page, /v-if="client\.enabled === false" class="pin-row__stopped"[\s\S]*connections\.stopped[\s\S]*@click="restoreClient\(client\)"[\s\S]*connections\.restore/)
  const deviceSheetStart = page.indexOf('<MSheet :model-value="!!selectedClient"')
  const sheet = page.slice(deviceSheetStart, page.indexOf('<ConfirmDialog', deviceSheetStart))
  assert.match(sheet, /<MSwitchItem[\s\S]*selectedClient\.remoteAccess\.enabled[\s\S]*connections\.remote_device_enabled[\s\S]*connections\.remote_device_pause_help[\s\S]*setRemoteAccessEnabled/)
  assert.match(sheet, /connections\.remote_device_revoke[\s\S]*requestRemoteRevoke\(selectedClient\)/)
  assert.match(page, /action\.type === 'remote-revoke'[\s\S]*await revokeRemoteAccess\(action\.client\.uuid\)/)
  assert.doesNotMatch(page, /connections\.remote_access_allowed/)
  assert.doesNotMatch(page, /canConfigure|remote_access_panel_only/, 'node binding and the switches stay available in the Web UI')
  assert.ok(page.includes('remoteConnect.value.applyPending'), 'a failed restart is shown separately from the requested switch value')
  assert.ok(page.includes('v-if="remoteConnectMessage && !selectedClient && !remoteManagementOpen && !addNodeOpen && !batchNodesOpen"'), 'remote feedback appears in the open management sheet')
  assert.ok(page.includes(':disabled="remoteSwitchDisabled"'))
  assert.doesNotMatch(page, /:disabled="[^\"]*runtimeAvailable/, 'runtime availability cannot lock the remote connection switch after shutdown')
  assert.doesNotMatch(page, /connections.remote_access_restart_hint/)
  const remoteSheet = page.slice(page.indexOf('<MSheet :model-value="remoteManagementOpen"'), page.indexOf('<MSheet :model-value="addNodeOpen"'))
  assert.ok(remoteSheet.includes('MSwitchItem') && remoteSheet.includes('remoteConnectStatus') && remoteSheet.includes('remote_custom_sync_note'))
  const less = read('styles/m3e-web.less')
  assert.match(less, /\.pin-row__unpair \{[^}]*width: 44px; height: 44px;[^}]*color: var\(--md-sys-color-error\)/, 'a 44 px target in the error colour of the theme')
  assert.match(less, /\.pin-row__unpair:focus-visible \{ outline: 2px solid var\(--md-sys-color-error\)/)
})

test('remote connection is a separate stream page directly after client pairing', () => {
  const remote = read('views/RemoteConnect.vue')
  assert.ok(remote.includes(':disabled="remoteSwitchDisabled"'))
  const shell = read('views/WebShell.vue')
  assert.match(shell, /pin: \{ rail: 'stream', path: '\/pin'[\s\S]*?\n\s*'remote-connect': \{ rail: 'stream', path: '\/remote-connect'/)
  assert.match(shell, /'remote-connect': lazy\(\(\) => import\('\.\/RemoteConnect\.vue'\)\)/)
  assert.match(page, /const openRemotePage = webShell\?\.openRemotePage \?\?/)
  assert.match(shell, /if \(!embedded\) return jumpNav\.go\('remote-connect'\)/)
  assert.match(shell, /showFramePage\('remote-connect', path\)[\s\S]*?window\.parent\.postMessage\(\{ type: 'path-update', path \}/)
  assert.match(remote, /<MPage :title="\$t\('connections\.remote_access_title'\)"/)
  const helpActions = remote.split('<div class="remote-help-actions">')[1].split('</div>')[0]
  assert.match(helpActions, /@click="helpOpen = true"[\s\S]*@click="securityOpen = true"[\s\S]*@click="relayOpen = true"/)
  assert.match(remote, /class="remote-help-steps"[\s\S]*v-for="\(step, index\) in helpSteps"[\s\S]*v-model="securityOpen"[\s\S]*class="remote-help-security"[\s\S]*v-for="\(item, index\) in securityNotes"[\s\S]*remote_help_direct_only[\s\S]*remote_help_status_note/)
  assert.match(remote, /v-model="securityOpen" class="remote-help-dialog remote-security-dialog"[\s\S]*<ol class="remote-help-security">[\s\S]*v-for="\(item, index\) in securityNotes"[\s\S]*remote-help-security-number/)
  assert.equal((remote.match(/class="remote-dialog-close"/g) || []).length, 0, 'help dialogs do not add a duplicate close button')
  assert.doesNotMatch(remote, /remote_security_pairing_title|name="shield"/)
  assert.match(remote, /remote_security_connection_title[\s\S]*remote_security_status_title/)
  assert.match(remote, /class="pin-peer-row__edit-fields"[\s\S]*v-model="editingNodeName" type="text" autocomplete="off"[\s\S]*v-model="editingNodeAddress" type="text" autocomplete="off"/)
  assert.match(remote, /class="pin-peer-row__address-block">\s*<span v-if="node\.name"[^>]*>\{\{ node\.name \}\}<\/span>\s*<code class="pin-peer-row__address" :aria-label="\$t\('connections\.remote_custom_url'\)">\{\{ maskEasyTierPeer\(node\.peer\) \}\}<\/code>/)
  assert.match(remote, /icon="edit" :aria-label="\$t\('connections\.remote_custom_edit'\)"[\s\S]*icon="delete" :aria-label="\$t\('connections\.remote_custom_remove'\)"/)
  assert.match(remote, /icon="flag" :aria-label="\$t\('connections\.remote_custom_make_primary'\)/, 'primary-node action uses the flag icon')
  assert.match(page, /icon="flag" :aria-label="\$t\('connections\.remote_custom_make_primary'\)/, 'pairing page uses the same primary-node icon')
  const less = read('styles/m3e-web.less')
  assert.match(less, /grid-template-areas: "icon title" "body body" "actions actions"/)
  assert.match(less, /\.remote-help-notices p \{[^}]*background: var\(--md-sys-color-surface-container-high\)/)
  assert.doesNotMatch(less, /remote-security-dialog[^\n]*pink|remote-help-notices p:first-child[^\n]*tertiary-container/)
  assert.match(less, /\.pin-peer-row__edit-fields \{[^}]*grid-template-columns: minmax\(130px, 0\.8fr\) minmax\(240px, 1\.2fr\)/)
  assert.match(less, /@media \(max-width: 560px\)[^\n]*\.pin-peer-row__edit-fields \{ grid-template-columns: minmax\(0, 1fr\); \}/)
  assert.match(remote, /class="remote-help-dialog"/)
  assert.match(remote, /MChip v-if="remoteConnect\.savedPeers\.length"[\s\S]*remote_step_nodes_added[\s\S]*remoteConnect\.customPeers\.length[\s\S]*remote_step_nodes_bound/)
  assert.match(remote, /remote_custom_bound_title[\s\S]*remoteServiceStatus[\s\S]*remote_service_off[\s\S]*remote_service_started/)
  assert.match(remote, /<MChip v-if="remoteServiceStatus"/)
  assert.doesNotMatch(remote, /remote_access_state_unknown/)
  assert.doesNotMatch(page, /remote_access_state_unknown/)
  assert.match(remote, /href="\/pin"[\s\S]*chevron_right/)
  assert.doesNotMatch(remote.slice(remote.indexOf('① '), remote.indexOf('② ')), /remote_custom_catalogue_limit/)
  assert.deepEqual([...remote.matchAll(/<MSection :title=".[①②③④⑤] \$\{\$t\('connections\.(\w+)'\)/g)].map(match => match[1]),
    ['remote_custom_add_nodes', 'remote_custom_bound_title', 'remote_access_title', 'remote_step_invite', 'remote_step_pair'])
  assert.match(remote, /③ \$\{\$t\('connections\.remote_access_title'\)\}[\s\S]*<MSwitchItem[\s\S]*@update:model-value="setRemoteConnectEnabled"/)
  assert.match(remote, /④ [\s\S]*pairSheet\.openPairing\('remote'\)[\s\S]*⑤ [\s\S]*pairSheet\.openPairing\('pin'\)/)
  assert.doesNotMatch(remote, /pane_reload|icon="refresh"/, 'remote status has no manual reload button')
  assert.doesNotMatch(remote, /remote_status_process_running|remote-connect-status/)
  assert.match(remote, /setInterval[\s\S]*remoteConnect\.value\.applyPending/)
  assert.doesNotMatch(remote, /remote_access_restart_hint/)
  assert.doesNotMatch(remote, /runtimeAvailable[^\n]*:disabled/, 'runtime state does not lock a stopped service from being enabled')
  assert.equal(locales.zh.navbar.clients, '客户端配对')
})

test('QR generation requires a click and the guided sheet advances on an invited request', () => {
  const sheet = read('components/PairingSheet.vue')
  assert.match(page, /<PairingSheet ref="pairSheet"/)
  assert.match(read('views/RemoteConnect.vue'), /<PairingSheet ref="pairSheet" guided/)
  assert.match(sheet, /@click="generateQrCode"/)
  assert.match(sheet, /@click="generateInvite">\{\{ \$t\('pin\.qr_generate_remote'\)/)
  assert.match(sheet, /remotePairing\.value \? 'pin\.qr_remote' : 'pin\.qr_pairing'/)
  assert.doesNotMatch(sheet.slice(sheet.indexOf('const openPairing ='), sheet.indexOf('const closePairing =')), /generateQrCode|generateInvite/)
  assert.match(sheet, /<MSeg v-if="!guidedInvite && !reviewing && !awaitingApproval"/)
  assert.match(sheet, /const showPinForm = computed\(\(\) => !reviewing\.value/)
  assert.match(sheet, /const showQrPanel = computed\(\(\) => !reviewing\.value/)
  assert.match(sheet, /<RemoteApprovalCard v-for="client in inviteApprovals"/)
  assert.match(read('components/RemoteApprovalCard.vue'), /<MButton variant="filled"[\s\S]*\$emit\('review', client\)/)
  assert.match(sheet, /usePendingPin\(pinActive, inviteId,/)
  assert.match(sheet, /guidedInvite\.value && inviteId\.value && requests\.length\) pairMode\.value = 'pin'/)
  for (const [code, messages] of Object.entries(locales)) {
    assert.ok(messages.pin.qr_remote && messages.pin.qr_generate_remote, code)
    assert.notEqual(messages.pin.qr_pairing, messages.pin.qr_remote, code)
    assert.notEqual(messages.pin.qr_generate, messages.pin.qr_generate_remote, code)
    assert.equal(messages.connections.remote_help_steps.split('\n').length, 5, code)
  }
})

test('both relay partnership buttons open the same notice independently of node configuration', () => {
  const remote = read('views/RemoteConnect.vue')
  const header = remote.split('<div class="remote-help-actions">')[1].split('</div>')[0]
  const addNodes = remote.split('<MSheet :model-value="addNodeOpen"')[1].split('</MSheet>')[0]
  assert.doesNotMatch(remote.slice(remote.indexOf('① '), remote.indexOf('② ')), /relayOpen/)
  assert.match(read('styles/m3e-web.less'), /\.remote-help-actions \{[^}]*justify-content: flex-start/)
  const button = /<MButton [^>]*@click="relayOpen = true"[^>]*>\{\{ relay\.button \}\}<\/MButton>/
  for (const area of [header, addNodes]) {
    assert.match(area, button)
    assert.doesNotMatch(area.match(button)[0], /disabled|v-if/)
  }
  assert.equal(remote.match(/<MDialog v-model="relayOpen"/g)?.length, 1)
  const notice = remote.split('<MDialog v-model="relayOpen"')[1].split('</MDialog>')[0]
  assert.match(notice, /relay\.current[\s\S]*relay\.model[\s\S]*relay\.invitation[\s\S]*relay\.contact[\s\S]*relayEmail/)
  assert.match(notice, /:title="relay\.button"/)
  assert.doesNotMatch(notice, /remote-help-notices|<MIcon/)
  assert.match(remote, /remoteTexts\(locale\.value\)\.relay/)
  assert.match(notice, /@click="copyRelayEmail"/)
  assert.match(notice, /@click="relayOpen = false"/)
  assert.doesNotMatch(notice, /openAddNode|saveNodeDraft|setRemoteConnectEnabled/)
  assert.match(remote, /const relayEmail = 'alkaidlab@sky-hua\.xyz'/)
  assert.match(remote, /navigator\.clipboard\.writeText\(relayEmail\)/)
})

test('saved peers are edited as an ordered local draft; batch identification remains optional inside add', () => {
  const draft = read('composables/useRemotePeerDraft.js')
  assert.ok(page.includes('useRemotePeerDraft(pin,'))
  assert.match(page, /v-if="nodeDraftConflict" #actions>.*?remote_custom_conflict.*?@click="discardNodeDraft"/s)
  assert.match(page, /:disabled="!nodeDraftCanSave" @click="confirmSaveNodeDraft"/)
  assert.match(page, /@click="openAddNode"/)
  assert.match(page, /@click="editNode\(node\)"/)
  assert.match(page, /@click="removeNode\(node\.key\)"/)
  assert.match(page, /remote_custom_name_optional/)
  assert.match(draft, /remote_custom_duplicate_name/)
  assert.ok(draft.includes("peer: candidate.peer, name: ''"), 'batch-added nodes start with an empty optional name')
  assert.match(draft, /boundPeersDraft\.value = boundPeersDraft\.value\.filter\(\(peer\) => peer !== node\.peer\)/, 'removing a node removes it from the pending binding list')
  assert.match(page, /@click="makePrimary\(node\.key\)"/)
  assert.match(page, /:selected="isBound\(node\.peer\)"[\s\S]*@update:selected="\(selected\) => selected \? bindNode\(node\.key\) : unbindNode\(node\.key\)"/)
  assert.match(page, /@click="saveNodeDraft"/)
  assert.match(page, /@click="discardNodeDraft"/)
  assert.match(page, /@click="parseBatchNodes"/)
  assert.match(page, /@click="addBatchNodes"/)
  assert.match(draft, /parseEasyTierPeerCandidates\(batchNodeInput\.value, draftPeers\.value\)/)
  assert.ok(draft.includes('const MAX_SAVED_NODES = 128'))
  assert.ok(draft.includes('boundPeersDraft.value.length <= 3'))
  const addNodeSheet = page.slice(page.indexOf('<MSheet :model-value="addNodeOpen"'), page.indexOf('<MSheet :model-value="batchNodesOpen"'))
  assert.doesNotMatch(addNodeSheet, /connections\.remote_custom_paste|pasteSingleNode/)
  const batchNodeSheet = page.slice(page.indexOf('<MSheet :model-value="batchNodesOpen"'), page.indexOf('<ConfirmDialog :show="clearNodesConfirm"'))
  assert.doesNotMatch(batchNodeSheet, /connections\.remote_custom_paste|pasteBatchNodes/)
  assert.match(batchNodeSheet, /v-model="candidate\.selected"/)
  assert.match(page, /remote_custom_bound_count/)
  assert.doesNotMatch(page, /customPeerInput|customPeerCount|parseCustomPeers/, 'editing the saved list does not serialize it into a text box')
  assert.match(page, /@click="openPairing\('qr'\)"/)
})

test('the devices that cannot connect are one group of their own, below the others, under 「已停用」', () => {
  assert.match(page, /const listGroups = computed\(\(\) => \{\s*const on = groupClients\(shown\.value\.filter\(\(c\) => c\.enabled !== false\)\)\s*const off = shown\.value\.filter\(\(c\) => c\.enabled === false\)\s*return off\.length \? \[\.\.\.on, \{ kind: '__stopped', items: off \}\] : on/)
  assert.match(page, /group\.kind === '__stopped' \? \$t\('connections\.stopped'\)/)
})

test('disabling is in the danger zone of the device sheet, with cancel pairing; restoring a device asks nothing, disabling always asks', () => {
  const deviceSheetStart = page.indexOf('<MSheet :model-value="!!selectedClient"')
  const sheet = page.slice(deviceSheetStart, page.indexOf('<ConfirmDialog', deviceSheetStart))
  assert.match(sheet, /<section class="pin-danger" :aria-label="\$t\('connections\.danger_zone'\)">[\s\S]*connections\.disable_row[\s\S]*requestDisable\(selectedClient\)[\s\S]*connections\.unpair'\)[\s\S]*requestUnpair\(selectedClient\)/)
  assert.match(sheet, /<MBanner v-if="selectedClient\.enabled === false"[\s\S]*connections\.sheet_stopped[\s\S]*restoreClient\(selectedClient\)/, 'a stopped device offers 恢复 at the top of its sheet')
  assert.ok(sheet.indexOf('connections.sheet_stopped') < sheet.indexOf("connections.display_settings"), 'before the settings, where it is seen first')
  assert.match(page, /const requestDisable = \(client\) => \{\s*closeDevice\(\)\s*clientError\.value = ''\s*confirmAction\.value = \{ type: 'disable', client \}/)
  assert.match(page, /const restoreClient = async \(client\) => \{[\s\S]*setClientEnabled\(client\.uuid, true\)/)
  assert.doesNotMatch(page, /confirmAction\.value = \{ type: 'disable'[^}]*\}\s*\n?\s*return\s*\n\s*\}\s*\n\s*if \(await setClientEnabled\(client\.uuid, enabled\)/, 'the old rule (ask only while streaming) is gone')
})

test('three questions, each says what happens and what stays; the one for disabling says how to undo it; the one for all devices says how many', () => {
  const dialog = page.slice(page.indexOf('<ConfirmDialog'), page.indexOf('<MSnackbar'))
  assert.match(dialog, /connections\.disable_how/)
  assert.match(page, /t\('connections\.disable_title', \{ name: confirmAction\.value\.client\?\.name \}\)/)
  assert.match(page, /'connections\.unpair_all_body'[^\n]*\{ n: clients\.value\.length \}/)
  assert.match(dialog, /\{\{ confirmButtonLabel \}\}/, 'confirmation labels are computed for every action')
  assert.match(page, /confirmAction\.value\?\.type === 'unpair-all' \? t\('troubleshooting\.unpair_all'\) : t\('connections\.unpair'\)/, 'the computed label keeps the pairing action verbs')
  assert.match(page, /\{ id: 'toggle', icon: enabled \? 'block' : 'undo'/, 'the context menu says the same words')
})

test('every remote connection label has the same parameters in all locales', () => {
  const parameters = (text) => (text.match(/\{\w+\}/g) || []).sort()
  for (const [code, { connections }] of Object.entries(locales)) {
    for (const key of remoteKeys) {
      const text = connections[key]
      assert.ok(typeof text === 'string' && text.trim(), `${code} connections.${key}`)
      assert.deepEqual(parameters(text), parameters(locales.en.connections[key]), `${code} connections.${key}`)
    }
  }
})

test('every language has the words of the page and none of the old switch wording is left', () => {
  assert.equal(Object.keys(locales).length, 20)
  for (const [code, d] of Object.entries(locales)) {
    for (const k of NEW_KEYS) assert.ok(typeof d.connections[k] === 'string' && d.connections[k].length > 1, `${code} connections.${k}`)
    for (const k of OBSOLETE_KEYS) assert.equal(d.connections[k], undefined, `${code} connections.${k} is not used any more`)
    assert.equal(d.pin.unpair_all_confirm, undefined, `${code} pin.unpair_all_confirm`)
    for (const k of ['unpair_named', 'disable_title', 'unpair_title', 'restored', 'stopped_note']) assert.ok(d.connections[k].includes('{name}'), `${code} ${k} has {name}`)
    assert.ok(d.connections.unpair_all_body.includes('{n}'), `${code} unpair_all_body has {n}`)
  }
})

test('the words are 停用 / 恢复 / 取消配对 / 取消所有配对, the same in Simplified and Traditional Chinese', () => {
  const zh = locales.zh; const tw = locales.zh_TW
  assert.equal(zh.connections.stopped, '已停用'); assert.equal(zh.connections.restore, '恢复'); assert.equal(zh.connections.unpair, '取消配对'); assert.equal(zh.connections.disable_action, '停用')
  assert.equal(zh.troubleshooting.unpair_all, '取消所有配对'); assert.equal(tw.troubleshooting.unpair_all, '取消所有配對')
  assert.equal(tw.connections.stopped, '已停用'); assert.equal(tw.connections.restore, '恢復'); assert.equal(tw.connections.unpair, '取消配對')
  for (const d of [zh, tw]) for (const [k, v] of Object.entries(d.connections)) assert.doesNotMatch(v, /禁用|禁止连接|禁止連線|解除配对|解除配對/, `${k}: the old words are gone`)
  assert.equal(zh.connections.display_hint, '这些设置仅用于当前设备；停用时仍会保留。')
  assert.equal(zh.connections.remote_access_title, '远程连接')
  assert.equal(zh.connections.remote_custom_title, '节点')
  assert.equal(zh.connections.remote_custom_add_nodes, '添加节点')
  assert.equal(zh.connections.remote_status_not_configured, '未配置节点')
  assert.equal(zh.connections.remote_status_paused, '已暂停')
  assert.equal(zh.connections.remote_status_process_running, '远程服务已启动')
  assert.equal(zh.connections.remote_custom_primary, '主节点')
  assert.equal(zh.connections.remote_custom_backup, '备用节点')
  assert.equal(zh.connections.remote_custom_bind, '激活')
  assert.equal(zh.connections.remote_custom_unbind, '停用')
  assert.equal(zh.connections.remote_custom_bound_count, '已绑定 {count}/3 个节点，最多绑定 3 个。')
  assert.equal(zh.connections.remote_custom_bound_summary, '已绑定 {count} 个')
  assert.equal(zh.connections.remote_help_status_note, '进程已启动只表示远程服务正在运行，不代表节点可达或串流已连接。')
  assert.equal(zh.connections.remote_help_direct_only, '当前仅支持 P2P 直连，不提供流量中转。主机有公网 IPv4 也不保证能连通。连接失败时，请检查双方的 NAT、防火墙和网络规则，并确认两端都能访问已配置的节点。')
  assert.equal(zh.connections.remote_custom_save_apply, '保存并应用')
  assert.equal(zh.connections.remote_custom_save_draft, '保存节点')
  assert.equal(tw.connections.remote_access_title, '遠端連線')
  assert.equal(tw.connections.remote_status_not_configured, '尚未設定節點')
  assert.equal(tw.connections.remote_status_paused, '已暫停')
  assert.equal(tw.connections.remote_status_process_running, '遠端服務已啟動')
  assert.equal(zh.connections.remote_device_pause_help, '关闭后会暂停此设备的远程连接，配对仍会保留。设备仍可在“客户端”列表中重新启用；如需撤销设备的全部串流权限，请取消配对。')
})

test('the pairing wait texts are translated in every language that has them', () => {
  for (const [code, d] of Object.entries(locales)) {
    if (code.startsWith('en')) continue
    assert.notEqual(d.connections.waiting_client, locales.en.connections.waiting_client, `${code} waiting_client is not English`)
    assert.notEqual(d.connections.pairing, locales.en.connections.pairing, `${code} pairing is not English`)
  }
})

test('cancel all pairings captures every client and ends sessions only after saving succeeds', () => {
  const host = fs.readFileSync(path.join(web, '../../../../src/confighttp/clients.cpp'), 'utf8')
  const body = host.slice(host.indexOf('unpairAll('), host.indexOf('unpair(resp_https_t'))
  const snapshot = body.indexOf('const auto clients = nvhttp::get_all_clients()')
  const erases = body.indexOf('if (!nvhttp::erase_all_clients())')
  const ends = body.indexOf('terminate_sessions_of_all(clients,')
  assert.ok(snapshot > 0 && erases > snapshot && ends > erases)
  assert.match(body.slice(erases, ends), /put\("status", false\)[\s\S]*return;/)
  assert.match(body, /rtsp_stream::terminate_client_sessions\(uuid\)/)
})
