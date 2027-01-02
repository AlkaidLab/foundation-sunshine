import { computed, ref } from 'vue'
import { hostData } from './hostData.js'
import { apiJson, apiPostJson } from '../utils/apiFetch.js'
import { normalizeEasyTierPeer, peerNameKey } from '../utils/easyTierPeer.js'

const EDITABLE_CLIENT_FIELDS = ['name', 'hdrProfile', 'deviceSize', 'hdrBrightnessMode', 'hdrBrightnessMaxNits', 'hdrBrightnessMinNits', 'hdrBrightnessMaxFullFrameNits']

export const isColorProfileFile = (fileName) =>
  typeof fileName === 'string' && /\.(?:icc|icm)$/i.test(fileName)

export const formatHdrNits = (value, fractionDigits = 1, trimTrailingZeros = false) => {
  const number = Number(value)
  if (!Number.isFinite(number)) return '—'

  const formatted = number.toFixed(fractionDigits)
  return trimTrailingZeros
    ? formatted.replace(/(?:\.0+|(\.\d*?[1-9])0+)$/, '$1')
    : formatted
}

const isSuccessfulStatus = (status) => {
  const normalized = status?.toString().toLowerCase()
  return normalized === '1' || normalized === 'true'
}

/**
 * 客户端配对、权限与显示设置。
 */
export function usePin(translate = (key, { error } = {}) => key === 'connections.rename_partial'
  ? `Client name saved, but display settings were not saved: ${error}`
  : key) {
  const pairingDeviceName = ref('')
  const config = ref(null)
  const clients = ref([])
  const remoteConnect = ref({
    canApproveEnrollment: false,
    enabled: false,
    running: false,
    applyPending: false,
    runtimeStateKnown: true,
    runtimeAvailable: false,
    credentialsConfigured: false,
    peerOverridden: false,
    enabledOverridden: false,
    savedPeers: [],
    peerNames: {},
    customPeers: [],
  })
  const remoteConnectLoaded = ref(false)
  const remoteConnectSaving = ref(false)
  const remotePeerConflict = ref(false)
  const remoteConnectMessage = ref('')
  const remoteConnectMessageTone = ref('error')
  // A status message restates what the host is doing right now and is dropped
  // once the next list refresh shows the new state. A result message answers
  // something the user did and stays until the next remote access action.
  const remoteConnectMessageSticky = ref(false)
  const showRemoteMessage = (text, tone = 'error', sticky = true) => {
    remoteConnectMessage.value = text
    remoteConnectMessageTone.value = tone
    remoteConnectMessageSticky.value = sticky
  }
  const clearRemoteMessage = () => {
    remoteConnectMessage.value = ''
    remoteConnectMessageSticky.value = false
  }
  const hdrProfileList = ref([])
  const hasIccFileList = ref(false)
  const loading = ref(false)
  const hasRemotePeer = computed(() => remoteConnect.value.peerOverridden || remoteConnect.value.customPeers.length > 0)
  const remoteSwitchDisabled = computed(() => {
    const state = remoteConnect.value
    return loading.value || remoteConnectSaving.value || !remoteConnectLoaded.value || state.enabledOverridden ||
      (!state.enabled && (!state.credentialsConfigured || !hasRemotePeer.value))
  })
  const remoteSwitchInfo = computed(() => {
    const state = remoteConnect.value
    if (state.enabledOverridden) return 'connections.remote_access_switch_override'
    if (!state.credentialsConfigured) return 'connections.remote_access_needs_credentials'
    if (state.peerOverridden) return 'connections.remote_access_peer_override'
    if (!hasRemotePeer.value) return 'connections.remote_custom_bind_required'
    return state.runtimeAvailable ? 'connections.remote_access_description' : 'connections.remote_access_unavailable'
  })
  const saving = ref(false)
  const updating = ref(new Set())
  const clientError = ref('')
  const listError = ref('')
  const editingStates = {}
  const originalValues = {}

  const clearEditingState = (uuid) => {
    delete editingStates[uuid]
    delete originalValues[uuid]
  }

  const clearAllEditingStates = () => {
    Object.keys(editingStates).forEach(clearEditingState)
  }

  const parseClients = () => {
    try {
      return JSON.parse(config.value?.clients || '[]')
    } catch {
      return []
    }
  }

  const persistedClient = (client) => {
    const { hdrBrightnessRuntime: _runtime, enabled: _enabled, streaming: _streaming,
      remoteEnrollment: _remoteEnrollment, recentRemoteApproval: _recentApproval, remoteAccess: _remoteAccess, deviceSizeSet: _sizeSet, ...settings } = client
    return settings
  }

  // when the list was last read from the host: the page's "updated" stamp
  const clientsAt = ref(0)
  let latestListRequest = 0
  // A saved change supersedes any in-flight list, including its finally handler.
  const invalidatePendingList = () => {
    ++latestListRequest
    loading.value = false
  }
  // The host retains only the public invitation ID. A new page can revoke
  // it without restoring the QR, link or temporary private key.
  const activeInviteId = ref('')
  // A late response may still be revoking an older invitation.
  const cancellations = ref(new Map())
  const cancellingInvite = computed(() => cancellations.value.has(activeInviteId.value))
  const inviteCancelFailed = ref(false)
  function observeInvite(id) {
    if (id === activeInviteId.value) return
    activeInviteId.value = id
    inviteCancelFailed.value = false
  }
  function issuedInvite(id) {
    invalidatePendingList()
    observeInvite(id)
  }
  function cancelRemoteInvite(id) {
    if (!id) return Promise.resolve(false)
    if (!cancellations.value.has(id)) {
      cancellations.value.set(id, revokeInvite(id).finally(() => cancellations.value.delete(id)))
    }
    return cancellations.value.get(id)
  }
  async function revokeInvite(id) {
    try {
      const data = await apiPostJson('/api/remote-connect/invite/cancel', { id }, { keepalive: true, signal: AbortSignal.timeout(10000) })
      if (!isSuccessfulStatus(data.status)) throw new Error()
      if (activeInviteId.value === id) issuedInvite('')
      return true
    } catch {
      if (activeInviteId.value === id) inviteCancelFailed.value = true
      return false
    }
  }
  const refreshClients = async () => {
    const request = ++latestListRequest
    loading.value = true
    try {
      const data = await apiJson('/api/clients/list', { signal: AbortSignal.timeout(10000) })
      // An older poll can finish after a manual refresh or a conflict reload.
      if (request !== latestListRequest) return false

      if (!isSuccessfulStatus(data.status) || !Array.isArray(data.named_certs)) throw new Error('Invalid client list response')
      clientsAt.value = Date.now()

      if (data.remoteConnect && typeof data.remoteConnect.enabled === 'boolean') {
        remoteConnect.value = {
          canApproveEnrollment: data.remoteConnect.canApproveEnrollment === true,
          activeInviteId: data.remoteConnect.activeInviteId,
          enabled: data.remoteConnect.enabled,
          running: data.remoteConnect.running === true,
          applyPending: data.remoteConnect.applyPending === true,
          runtimeStateKnown: data.remoteConnect.runtimeStateKnown !== false,
          runtimeAvailable: data.remoteConnect.runtimeAvailable === true,
          credentialsConfigured: data.remoteConnect.credentialsConfigured === true,
          peerOverridden: data.remoteConnect.peerOverridden === true,
          enabledOverridden: data.remoteConnect.enabledOverridden === true,
          savedPeers: Array.isArray(data.remoteConnect.savedPeers)
            ? data.remoteConnect.savedPeers.filter((peer) => typeof peer === 'string')
            : (Array.isArray(data.remoteConnect.customPeers) ? data.remoteConnect.customPeers.filter((peer) => typeof peer === 'string') : []),
          peerNames: data.remoteConnect.peerNames && typeof data.remoteConnect.peerNames === 'object'
            ? Object.fromEntries(Object.entries(data.remoteConnect.peerNames).filter(([peer, name]) => typeof peer === 'string' && typeof name === 'string'))
            : {},
          customPeer: typeof data.remoteConnect.customPeer === 'string' ? data.remoteConnect.customPeer : '',
          customPeers: Array.isArray(data.remoteConnect.customPeers)
            ? data.remoteConnect.customPeers.filter((peer) => typeof peer === 'string')
            : (typeof data.remoteConnect.customPeer === 'string' && data.remoteConnect.customPeer ? [data.remoteConnect.customPeer] : []),
        }
        const state = remoteConnect.value
        if (!state.canApproveEnrollment) observeInvite('')
        else if (typeof state.activeInviteId === 'string' && (state.runtimeStateKnown || state.activeInviteId)) observeInvite(state.activeInviteId)
        remoteConnectLoaded.value = true
        if (!remoteConnectMessageSticky.value) remoteConnectMessage.value = ''
      } else {
        remoteConnectLoaded.value = false
        showRemoteMessage(translate('connections.remote_access_unavailable'), 'warn', false)
      }

      const tmpClients = parseClients()
      clients.value = data.named_certs.map((client) => {
        const stored = tmpClients.find(({ uuid }) => uuid === client.uuid)
        const draft = editingStates[client.uuid] ? clients.value.find((item) => item.uuid === client.uuid) : null
        const merged = { ...(stored ? persistedClient(stored) : {}), ...(draft ? persistedClient(draft) : {}), ...client }
        merged.enabled = client.enabled !== false
        merged.remoteAccess = client.remoteAccess && typeof client.remoteAccess.enabled === 'boolean'
          ? { enabled: client.remoteAccess.enabled, pending: client.remoteAccess.pending === true }
          : null
        merged.hdrProfile ??= ''
        // 如果客户端没有deviceSize，设置默认值为medium (deviceSizeSet: the size was chosen, not defaulted; the list shows a chosen size even when it is the default)
        merged.deviceSizeSet = !!merged.deviceSize
        if (!merged.deviceSize) {
          merged.deviceSize = 'medium'
        }
        merged.hdrBrightnessMode ||= 'auto'
        merged.hdrBrightnessMaxNits ??= 1000
        merged.hdrBrightnessMinNits ??= 0.001
        merged.hdrBrightnessMaxFullFrameNits ??= 1000
        return merged
      })
      listError.value = ''
      return true
    } catch (error) {
      if (request !== latestListRequest) return false
      console.error('Failed to refresh clients:', error)
      listError.value = error.message
      return false
    } finally {
      if (request === latestListRequest) loading.value = false
    }
  }

  const remoteConnectErrorKey = (code) => ({
    credentials_required: 'connections.remote_access_needs_credentials',
    custom_peer_required: 'connections.remote_custom_bind_required',
    startup_override: 'connections.remote_access_switch_override',
    invalid_peer: 'connections.remote_custom_invalid',
    apply_pending: 'connections.remote_access_applying',
    invalid_settings: 'connections.action_failed',
    invalid_device_or_settings: 'connections.action_failed',
    service_unavailable: 'connections.remote_access_unavailable',
  })[code] || 'connections.action_failed'

  const markRemoteAccessPending = (pending) => {
    for (const client of clients.value) {
      if (client.remoteAccess) client.remoteAccess.pending = pending
    }
  }

  const setRemoteConnectEnabled = async (enabled) => {
    if (remoteConnectSaving.value) return false
    remoteConnectSaving.value = true
    clearRemoteMessage()
    try {
      const data = await apiPostJson('/api/remote-connect/enabled', { enabled })
      if (data.saved === true) {
        invalidatePendingList()
        remoteConnect.value = {
          ...remoteConnect.value,
          enabled: data.enabled === true,
          running: data.running === true,
          applyPending: data.applyPending === true,
          runtimeStateKnown: data.runtimeStateKnown !== false,
        }
        markRemoteAccessPending(data.applyPending === true)
        if (data.status !== true && data.applyPending !== true) {
          showRemoteMessage(translate('connections.remote_access_starting'), 'warn', false)
        }
        return true
      }
      showRemoteMessage(translate(remoteConnectErrorKey(data.code)))
      return false
    } catch (error) {
      console.error('Failed to update remote access:', error)
      showRemoteMessage(translate('connections.remote_access_unavailable'))
      return false
    } finally {
      remoteConnectSaving.value = false
    }
  }

  const saveRemoteCustomPeers = async (peers, boundPeers = peers, peerNames = {}, expected, confirmStop = false) => {
    if (remoteConnectSaving.value) return false
    if (!Array.isArray(peers) || !Array.isArray(boundPeers) || boundPeers.length > 3 || !peerNames || typeof peerNames !== 'object' || Array.isArray(peerNames)) {
      showRemoteMessage(translate('connections.remote_custom_invalid'))
      return false
    }
    const normalizedPeers = peers.map(normalizeEasyTierPeer)
    const normalizedBoundPeers = boundPeers.map(normalizeEasyTierPeer)
    if (normalizedPeers.some((peer) => !peer) || normalizedBoundPeers.some((peer) => !peer) ||
        new Set(normalizedPeers).size !== normalizedPeers.length || new Set(normalizedBoundPeers).size !== normalizedBoundPeers.length ||
        normalizedBoundPeers.some((peer) => !normalizedPeers.includes(peer))) {
      showRemoteMessage(translate('connections.remote_custom_invalid'))
      return false
    }
    const normalizedNames = {}
    const usedNames = new Set()
    for (const [inputPeer, inputName] of Object.entries(peerNames)) {
      const peer = normalizeEasyTierPeer(inputPeer)
      if (!peer || !normalizedPeers.includes(peer) || typeof inputName !== 'string') {
        showRemoteMessage(translate('connections.remote_custom_invalid'))
        return false
      }
      const name = inputName.trim()
      if (!name) continue
      const nameLength = [...name].length
      const normalizedName = peerNameKey(name)
      if (nameLength > 48 || /[\u0000-\u001f\u007f]/u.test(name) || usedNames.has(normalizedName)) {
        showRemoteMessage(translate(usedNames.has(normalizedName) ? 'connections.remote_custom_duplicate_name' : 'connections.remote_custom_invalid_name'))
        return false
      }
      usedNames.add(normalizedName)
      normalizedNames[peer] = name
    }
    remoteConnectSaving.value = true
    clearRemoteMessage()
    try {
      const data = await apiPostJson('/api/remote-connect/custom-peer', {
        peers: normalizedPeers, peerNames: normalizedNames, boundPeers: normalizedBoundPeers, expected,
        ...(confirmStop ? { confirmStop: true } : {}),
      })
      if (data.saved === true) {
        invalidatePendingList()
        remotePeerConflict.value = false
        const customPeer = data.peer || ''
        const savedPeers = Array.isArray(data.peers) ? data.peers : (customPeer ? [customPeer] : [])
        remoteConnect.value = {
          ...remoteConnect.value,
          savedPeers: Array.isArray(data.peers) ? data.peers : normalizedPeers,
          peerNames: data.peerNames && typeof data.peerNames === 'object' ? data.peerNames : normalizedNames,
          customPeer,
          customPeers: Array.isArray(data.boundPeers) ? data.boundPeers : savedPeers,
          enabled: data.enabled === true,
          running: data.running === true,
          applyPending: data.applyPending === true,
          runtimeStateKnown: data.runtimeStateKnown ?? remoteConnect.value.runtimeStateKnown,
        }
        markRemoteAccessPending(data.applyPending === true)
        if (data.code) {
          showRemoteMessage(translate(remoteConnectErrorKey(data.code)), data.code === 'apply_pending' ? 'warn' : 'error', data.code !== 'apply_pending')
        }
        return true
      }
      showRemoteMessage(translate(remoteConnectErrorKey(data.code)))
      return false
    } catch (error) {
      const code = error.data?.code || error.code
      if (error.status === 409 && (code === 'peer_conflict' || code === 'stop_confirmation_required')) {
        // A switch-only change keeps the draft available for confirmation.
        remotePeerConflict.value = code === 'peer_conflict'
        remoteConnectLoaded.value = false
        await refreshClients()
        return false
      }
      console.error('Failed to save custom discovery peers:', error)
      showRemoteMessage(translate('connections.remote_custom_save_failed'))
      return false
    } finally {
      remoteConnectSaving.value = false
    }
  }

  const setRemoteAccessEnabled = async (uuid, enabled) => {
    if (remoteConnectSaving.value || updating.value.has(uuid)) return false
    remoteConnectSaving.value = true
    updating.value.add(uuid)
    clearRemoteMessage()
    try {
      const data = await apiPostJson('/api/clients/remote-access', { uuid, enabled })
      if (data.saved === true) {
        invalidatePendingList()
        const client = clients.value.find((item) => item.uuid === uuid)
        if (client) client.remoteAccess = { enabled: data.enabled === true, pending: data.applyPending === true }
        if (typeof data.hostEnabled === 'boolean') {
          remoteConnect.value = {
            ...remoteConnect.value,
            enabled: data.hostEnabled,
            running: data.running === true,
            applyPending: data.applyPending === true,
            runtimeStateKnown: data.runtimeStateKnown !== false,
          }
        }
        markRemoteAccessPending(data.applyPending === true)
        if (data.code === 'credentials_required') {
          showRemoteMessage(translate('connections.remote_access_needs_credentials'), 'warn')
        } else if (data.status !== true && data.applyPending !== true) {
          showRemoteMessage(translate('connections.remote_access_starting'), 'warn', false)
        }
        return true
      }
      showRemoteMessage(translate(remoteConnectErrorKey(data.code)))
      return false
    } catch (error) {
      console.error('Failed to update device remote access:', error)
      showRemoteMessage(translate('connections.remote_access_unavailable'))
      return false
    } finally {
      updating.value.delete(uuid)
      remoteConnectSaving.value = false
    }
  }

  const clearRemoteGrant = (client) => {
    client.remoteAccess = null
    delete client.recentRemoteApproval
  }

  // A lost acknowledgement must not replay a revoke against a later grant.
  const confirmRemoteRevocation = async (uuid) => {
    const data = await apiJson('/api/clients/list', { cache: 'no-store', signal: AbortSignal.timeout(10000) })
    if (!isSuccessfulStatus(data.status) || !Array.isArray(data.named_certs) ||
        data.remoteConnect?.grantsKnown !== true || data.remoteConnect.applyPending !== false) return false
    const paired = data.named_certs.find(item => item.uuid === uuid)
    return !!paired && !Object.hasOwn(paired, 'remoteAccess')
  }

  const revokeRemoteAccess = async (uuid) => {
    if (!uuid || remoteConnectSaving.value || updating.value.has(uuid) ||
        !clients.value.some(client => client.uuid === uuid && client.remoteAccess)) return false
    remoteConnectSaving.value = true
    updating.value.add(uuid)
    clearRemoteMessage()
    try {
      const data = await apiPostJson('/api/clients/revoke-remote-access', { uuid }, { signal: AbortSignal.timeout(10000) }).catch(() => null)
      if (!isSuccessfulStatus(data?.status) && !(await confirmRemoteRevocation(uuid))) return false
      invalidatePendingList()
      // Keep the open editor and its unsaved display/name fields intact.
      const client = clients.value.find(item => item.uuid === uuid)
      if (client) clearRemoteGrant(client)
      return true
    } catch {
      return false
    } finally {
      updating.value.delete(uuid)
      remoteConnectSaving.value = false
    }
  }

  const setClientEnabled = async (uuid, enabled) => {
    if (updating.value.has(uuid)) return false
    updating.value.add(uuid)
    clientError.value = ''
    try {
      const data = await apiPostJson('/api/clients/update', { uuid, enabled })
      const successful = isSuccessfulStatus(data.status)
      if (!successful && data.permission_saved !== true) throw new Error(data.error || 'Client permission update failed')
      invalidatePendingList()
      const client = clients.value.find((item) => item.uuid === uuid)
      if (client) {
        client.enabled = data.enabled ?? enabled
        if (!client.enabled) client.streaming = false
      }
      if (!successful) clientError.value = data.error || 'Remote access could not restart'
      return successful
    } catch (error) {
      clientError.value = error.message
      return false
    } finally {
      updating.value.delete(uuid)
    }
  }

  // A credential reload can hold the host lock for up to two seconds.
  // Recheck a busy snapshot without repeating a write or waiting indefinitely.
  const refreshRemoteResult = async () => {
    for (const wait of [0, 400, 1700]) {
      if (wait) await new Promise(resolve => setTimeout(resolve, wait))
      if (!await refreshClients() || !remoteConnect.value.canApproveEnrollment) return false
      if (remoteConnect.value.runtimeStateKnown) break
    }
    return true
  }

  const approveRemoteEnrollment = async (uuid, requestId) => {
    let status
    try {
      const data = await apiPostJson('/api/clients/approve-remote-enrollment', { uuid, request_id: requestId }, { signal: AbortSignal.timeout(10000) })
      status = data?.status
    } catch { /* The host may have accepted the POST. Check its receipt below. */ }
    if (isSuccessfulStatus(status)) {
      void refreshClients()
      return true
    }
    // A dropped or truncated response is ambiguous. Match both IDs and
    // never infer approval from the device's general remote access status.
    if (await refreshRemoteResult() &&
        clients.value.some(client => client.uuid === uuid && client.recentRemoteApproval?.requestId === requestId)) return true
    return status === false || status === 'false' ? false : null
  }

  const undoRemoteEnrollment = async (uuid, requestId) => {
    try {
      const data = await apiPostJson('/api/clients/undo-remote-enrollment', { uuid, request_id: requestId }, { signal: AbortSignal.timeout(10000) })
      void refreshClients()
      return isSuccessfulStatus(data.status)
    } catch {
      return false
    }
  }

  const unpairAll = async () => {
    clientError.value = ''
    try {
      const data = await apiJson('/api/clients/unpair-all', { method: 'POST' })
      if (isSuccessfulStatus(data.remote_revoked)) {
        invalidatePendingList()
        clients.value.forEach(clearRemoteGrant)
      }
      if (!isSuccessfulStatus(data.status)) throw new Error(data.error || 'Failed to unpair clients')
      clearAllEditingStates()
      await refreshClients()
      return true
    } catch (error) {
      console.error('Failed to unpair all:', error)
      clientError.value = error.message
      return false
    }
  }

  const unpairSingle = async (uuid) => {
    clientError.value = ''
    try {
      const data = await apiPostJson('/api/clients/unpair', { uuid })
      if (!isSuccessfulStatus(data.status)) throw new Error(data.error || 'Failed to unpair client')
      clearEditingState(uuid)
      await refreshClients()
      return true
    } catch (error) {
      console.error('Failed to unpair client:', error)
      clientError.value = error.message
      return false
    }
  }

  const startEdit = (uuid) => {
    const client = clients.value.find((c) => c.uuid === uuid)
    if (client && !editingStates[uuid]) {
      originalValues[uuid] = { ...client }
    }
    editingStates[uuid] = true
  }

  const cancelEdit = (uuid) => {
    const client = clients.value.find((c) => c.uuid === uuid)
    if (client && originalValues[uuid]) {
      for (const field of EDITABLE_CLIENT_FIELDS) client[field] = originalValues[uuid][field]
    }
    editingStates[uuid] = false
  }

  const saveClient = async (uuid) => {
    if (!config.value) return false

    saving.value = true
    clientError.value = ''
    let renamed = false
    try {
      const tmpClients = parseClients()
      const client = clients.value.find((c) => c.uuid === uuid)
      if (!client) return false

      if (originalValues[uuid] && client.name !== originalValues[uuid].name) {
        const name = client.name
        const rename = await apiPostJson('/api/clients/rename', { uuid, name })
        if (!isSuccessfulStatus(rename.status)) throw new Error(rename.error || 'Client rename failed')
        originalValues[uuid].name = name
        renamed = true
      }

      const index = tmpClients.findIndex((c) => c.uuid === uuid)
      if (index >= 0) {
        tmpClients[index] = client
      } else {
        tmpClients.push(client)
      }

      const serializedClients = JSON.stringify(tmpClients.map(persistedClient))
      const data = await apiPostJson('/api/clients/list', { clients: serializedClients })

      if (!isSuccessfulStatus(data.status)) throw new Error(data.error || 'Failed to save client settings')
      config.value.clients = serializedClients
      editingStates[uuid] = false
      originalValues[uuid] = { ...client }
      return true
    } catch (error) {
      console.error('Failed to save client:', error)
      clientError.value = renamed ? translate('connections.rename_partial', { error: error.message }) : error.message
      return false
    } finally {
      saving.value = false
    }
  }

  const pairClient = async (pin, name, id, approveInvite) => {
    clientError.value = ''
    if (!id) return false
    try {
      const data = await apiPostJson('/api/pin', { pin, name, id, approveInvite })
      if (!isSuccessfulStatus(data.status)) throw new Error(data.error || 'Pairing failed')
      return true
    } catch (error) {
      clientError.value = error.message
      return false
    }
  }

  const loadConfig = async () => {
    try {
      const data = await hostData.refresh('config')
      config.value = data
    } catch (error) {
      console.error('Failed to load config:', error)
    }
  }

  const loadColorProfiles = async () => {
    try {
      const data = await apiJson('/api/color-profiles')
      if (isSuccessfulStatus(data.status) && data.supported !== false) {
        hasIccFileList.value = true
        hdrProfileList.value = (data.profiles || []).filter(isColorProfileFile)
        return
      }
    } catch (error) {
      console.error('Failed to load color profiles:', error)
    }

    // Older desktop shells expose the same information through their bridge.
    if (globalThis.window?.electron?.getIccFileList) {
      hasIccFileList.value = true
      globalThis.window.electron.getIccFileList((files = []) => {
        hdrProfileList.value = files.filter(isColorProfileFile)
      })
    } else {
      hasIccFileList.value = false
    }
  }

  return {
    pairingDeviceName,
    config,
    clients,
    remoteConnect,
    remoteConnectLoaded,
    remoteSwitchDisabled,
    remoteSwitchInfo,
    remoteConnectSaving,
    remotePeerConflict,
    remoteConnectMessage,
    remoteConnectMessageTone,
    clientsAt,
    hdrProfileList,
    hasIccFileList,
    loading,
    saving,
    updating,
    clientError,
    listError,
    setClientEnabled,
    activeInviteId, cancellingInvite, inviteCancelFailed, issuedInvite, cancelRemoteInvite, refreshRemoteResult,
    approveRemoteEnrollment,
    undoRemoteEnrollment,
    pairClient,
    refreshClients,
    setRemoteConnectEnabled,
    saveRemoteCustomPeers,
    setRemoteAccessEnabled,
    revokeRemoteAccess,
    unpairAll,
    unpairSingle,
    saveClient,
    startEdit,
    cancelEdit,
    loadConfig,
    loadColorProfiles,
  }
}
