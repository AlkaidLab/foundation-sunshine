import { computed, ref, shallowRef, watch } from 'vue'
import { normalizeEasyTierPeer, parseEasyTierPeerCandidates, peerCatalogueChanged, peerNameKey } from '../utils/easyTierPeer.js'

export const MAX_SAVED_NODES = 128

const sameOrder = (peers, other) => peers.length === other.length && peers.every((peer, index) => peer === other[index])

// Both lists are ordered. The host may return the name map in a different key order.
const samePeerSettings = (base, current) =>
  sameOrder(base.peers, current.peers) && sameOrder(base.boundPeers, current.boundPeers) &&
  Object.keys(base.peerNames).length === Object.keys(current.peerNames).length &&
  Object.entries(base.peerNames).every(([peer, name]) => current.peerNames[peer] === name)

export function useRemotePeerDraft(pin, t, onSaved) {
  const {
    remoteConnect, remoteConnectLoaded, remoteConnectSaving, remotePeerConflict, loading,
    remoteConnectMessage, remoteConnectMessageTone, saveRemoteCustomPeers,
  } = pin
  const remoteManagementOpen = ref(false)
  const nodeDraft = ref([])
  const nodeDraftBase = shallowRef(null)
  const boundPeersDraft = ref([])
  let nodeKey = 0
  const editingNodeKey = ref(null)
  const editingNodeAddress = ref('')
  const editingNodeName = ref('')
  const addNodeOpen = ref(false)
  const newNodeAddress = ref('')
  const newNodeName = ref('')
  const batchNodesOpen = ref(false)
  const batchNodeInput = ref('')
  const batchCandidates = ref([])
  const clearNodesConfirm = ref(false)
  const startConfirm = ref(false)
  const savingDraft = ref(false)

  // Keep the exact list response as the precondition, separate from editable rows.
  const savedSettings = computed(() => {
    const { savedPeers, peerNames, customPeers } = remoteConnect.value
    return { peers: [...(savedPeers || customPeers || [])], peerNames: { ...peerNames }, boundPeers: [...(customPeers || [])] }
  })
  const draftPeers = computed(() => nodeDraft.value.map((node) => node.peer))
  const peerNamesDraft = computed(() => Object.fromEntries(nodeDraft.value.filter((node) => node.name.trim()).map((node) => [node.peer, node.name.trim()])))
  const boundPeersDirty = computed(() => !sameOrder(boundPeersDraft.value, nodeDraftBase.value?.boundPeers || []))
  const nodeDraftDirty = computed(() => {
    const base = nodeDraftBase.value
    return !!base && (boundPeersDirty.value || peerCatalogueChanged(nodeDraft.value, base.peers, base.peerNames))
  })
  const editorOpen = computed(() => editingNodeKey.value !== null || addNodeOpen.value || batchNodesOpen.value)
  const hasLocalEdits = computed(() => nodeDraftDirty.value || editorOpen.value)
  // A successful POST updates remoteConnect before its caller can adopt the new base.
  const baseOutdated = computed(() => remotePeerConflict.value ||
    (!savingDraft.value && !!nodeDraftBase.value && !samePeerSettings(nodeDraftBase.value, savedSettings.value)))
  const nodeDraftConflict = computed(() => baseOutdated.value && hasLocalEdits.value)
  const stopBlocked = computed(() => boundPeersDirty.value && !boundPeersDraft.value.length &&
    remoteConnect.value.enabled && remoteConnect.value.enabledOverridden && remoteConnect.value.peerOverridden)
  const nodeDraftCanSave = computed(() => remoteConnectLoaded.value && !loading.value && !remoteConnectSaving.value && !savingDraft.value &&
    nodeDraftDirty.value && !nodeDraftConflict.value && !editorOpen.value && !stopBlocked.value &&
    nodeDraft.value.length <= MAX_SAVED_NODES && boundPeersDraft.value.length <= 3 &&
    boundPeersDraft.value.every((peer) => draftPeers.value.includes(peer)))

  const canStartDraft = computed(() => nodeDraftCanSave.value && !remoteConnect.value.enabled &&
    !remoteConnect.value.enabledOverridden && remoteConnect.value.credentialsConfigured &&
    (boundPeersDraft.value.length > 0 || remoteConnect.value.peerOverridden))
  const remoteSwitchDisabled = computed(() => !remoteConnect.value.enabled && hasLocalEdits.value
    ? !canStartDraft.value
    : pin.remoteSwitchDisabled.value)
  const remoteSwitchInfo = computed(() => canStartDraft.value && !remoteConnect.value.peerOverridden
    ? 'connections.remote_start_unsaved'
    : pin.remoteSwitchInfo.value)

  const editingNodeError = computed(() => peerFieldError(editingNodeAddress.value, editingNodeKey.value))
  const newNodeError = computed(() => peerFieldError(newNodeAddress.value))
  const editingNodeNameError = computed(() => peerNameError(editingNodeName.value, editingNodeKey.value))
  const newNodeNameError = computed(() => peerNameError(newNodeName.value))
  const batchSelectedCount = computed(() => batchCandidates.value.filter((candidate) => candidate.selected).length)
  const boundIndex = (peer) => boundPeersDraft.value.indexOf(peer)
  const peerFieldError = (value, currentKey = null) => {
    const normalized = normalizeEasyTierPeer(value)
    if (normalized === null) return value.trim() ? t('connections.remote_custom_invalid') : t('connections.remote_custom_required')
    if (!normalized) return t('connections.remote_custom_required')
    const duplicate = nodeDraft.value.some((node) => node.key !== currentKey && node.peer === normalized)
    return duplicate ? t('connections.remote_custom_duplicate') : ''
  }
  const peerNameError = (value, currentKey = null) => {
    const name = value.trim()
    if (!name) return ''
    if ([...name].length > 48 || /[\u0000-\u001f\u007f]/u.test(name)) return t('connections.remote_custom_invalid_name')
    const normalizedName = peerNameKey(name)
    const duplicate = nodeDraft.value.some((node) => node.key !== currentKey && peerNameKey(node.name) === normalizedName)
    return duplicate ? t('connections.remote_custom_duplicate_name') : ''
  }

  const openRemoteManagement = () => { remoteManagementOpen.value = true }
  const closeRemoteManagement = () => { remoteManagementOpen.value = false }
  const openAddNode = () => {
    newNodeAddress.value = ''
    newNodeName.value = ''
    remoteManagementOpen.value = false
    addNodeOpen.value = true
  }
  const closeAddNode = () => {
    addNodeOpen.value = false
    remoteManagementOpen.value = true
  }
  const addSingleNode = () => {
    const peer = normalizeEasyTierPeer(newNodeAddress.value)
    if (!peer || newNodeError.value || newNodeNameError.value || nodeDraft.value.length >= MAX_SAVED_NODES) return
    nodeDraft.value.push({ key: ++nodeKey, peer, name: newNodeName.value.trim() })
    if (!boundPeersDraft.value.length) boundPeersDraft.value.push(peer)
    closeAddNode()
  }
  const isBound = (peer) => boundPeersDraft.value.includes(peer)
  const bindNode = (key) => {
    const node = nodeDraft.value.find((item) => item.key === key)
    if (node && boundPeersDraft.value.length < 3 && !isBound(node.peer)) boundPeersDraft.value.push(node.peer)
  }
  const unbindNode = (key) => {
    const node = nodeDraft.value.find((item) => item.key === key)
    if (node) boundPeersDraft.value = boundPeersDraft.value.filter((peer) => peer !== node.peer)
  }
  const editNode = (node) => {
    editingNodeKey.value = node.key
    editingNodeAddress.value = node.peer
    editingNodeName.value = node.name
  }
  const cancelEditNode = () => {
    editingNodeKey.value = null
    editingNodeAddress.value = ''
    editingNodeName.value = ''
  }
  const saveEditedNode = () => {
    const peer = normalizeEasyTierPeer(editingNodeAddress.value)
    const node = nodeDraft.value.find((item) => item.key === editingNodeKey.value)
    if (!node || !peer || editingNodeError.value || editingNodeNameError.value) return
    const previousPeer = node.peer
    node.peer = peer
    node.name = editingNodeName.value.trim()
    boundPeersDraft.value = boundPeersDraft.value.map((boundPeer) => boundPeer === previousPeer ? peer : boundPeer)
    cancelEditNode()
  }
  const removeNode = (key) => {
    const node = nodeDraft.value.find((item) => item.key === key)
    if (node) boundPeersDraft.value = boundPeersDraft.value.filter((peer) => peer !== node.peer)
    nodeDraft.value = nodeDraft.value.filter((item) => item.key !== key)
  }
  const makePrimary = (key) => {
    const node = nodeDraft.value.find((item) => item.key === key)
    if (!node) return
    const index = boundIndex(node.peer)
    if (index > 0) boundPeersDraft.value.unshift(...boundPeersDraft.value.splice(index, 1))
  }

  const resetNodeDraft = () => {
    const saved = savedSettings.value
    nodeDraftBase.value = saved
    nodeDraft.value = saved.peers.map((peer) => ({ key: ++nodeKey, peer, name: saved.peerNames[peer] || '' }))
    boundPeersDraft.value = [...saved.boundPeers]
    remotePeerConflict.value = false
    clearNodesConfirm.value = false
    cancelEditNode()
  }

  // Closing a sheet does not end an inline edit. Cancelling the last edit can make a stale draft clean again.
  watch([remoteConnectLoaded, baseOutdated, hasLocalEdits, stopBlocked], ([loaded, outdated, editing, blocked]) => {
    if (!loaded || outdated || blocked) {
      clearNodesConfirm.value = false
    }
    if (loaded && !editing && (!nodeDraftBase.value || outdated)) resetNodeDraft()
  }, { immediate: true })

  const discardNodeDraft = () => {
    if (!remoteConnectLoaded.value || remoteConnectSaving.value) return
    resetNodeDraft()
  }
  const needsStopConfirmation = () => boundPeersDirty.value && !boundPeersDraft.value.length && remoteConnect.value.enabled
  const persistNodeDraft = async (confirmStop = false) => {
    if (!nodeDraftCanSave.value) return
    savingDraft.value = true
    try {
      const saved = await saveRemoteCustomPeers(draftPeers.value, boundPeersDraft.value, peerNamesDraft.value, nodeDraftBase.value, confirmStop)
      if (!saved) {
        // Another window can turn the host on after our last poll. Recheck
        // the refreshed state before asking the user to stop it.
        if (!confirmStop && remoteConnectLoaded.value && needsStopConfirmation() &&
            !remotePeerConflict.value && samePeerSettings(nodeDraftBase.value, savedSettings.value)) {
          clearNodesConfirm.value = true
        }
        return
      }
      resetNodeDraft()
      if (!remoteConnectMessage.value) onSaved()
      return true
    } finally {
      savingDraft.value = false
    }
  }
  const saveNodeDraft = async () => {
    if (!nodeDraftCanSave.value || clearNodesConfirm.value) return
    if (needsStopConfirmation()) {
      clearNodesConfirm.value = true
      return
    }
    await persistNodeDraft()
  }
  const confirmSaveNodeDraft = async () => {
    if (!clearNodesConfirm.value) return
    await persistNodeDraft(true)
  }

  const setRemoteConnectEnabled = (enabled) => {
    if (remoteSwitchDisabled.value || startConfirm.value) return
    if (enabled && nodeDraftDirty.value) {
      startConfirm.value = true
      return
    }
    return pin.setRemoteConnectEnabled(enabled)
  }
  const confirmStart = async () => {
    if (!startConfirm.value || !canStartDraft.value) return
    startConfirm.value = false
    const requested = [...boundPeersDraft.value]
    if (!await persistNodeDraft()) return
    const state = remoteConnect.value
    if (state.enabled || state.applyPending || pin.remoteSwitchDisabled.value ||
        remoteConnectMessage.value || !sameOrder(requested, state.customPeers)) return
    await pin.setRemoteConnectEnabled(true)
  }
  watch(canStartDraft, (ready) => {
    if (!ready) startConfirm.value = false
  })

  watch(batchNodeInput, () => { batchCandidates.value = [] }, { flush: 'sync' })
  const openBatchNodes = () => {
    batchNodeInput.value = ''
    addNodeOpen.value = false
    batchNodesOpen.value = true
  }
  const closeBatchNodes = () => {
    batchNodesOpen.value = false
    addNodeOpen.value = true
  }
  const parseBatchNodes = () => {
    let slotsRemaining = Math.max(0, MAX_SAVED_NODES - nodeDraft.value.length)
    batchCandidates.value = parseEasyTierPeerCandidates(batchNodeInput.value, draftPeers.value).map((candidate) => {
      const selected = !!candidate.peer && !candidate.duplicate && slotsRemaining > 0
      if (selected) slotsRemaining -= 1
      return { ...candidate, key: ++nodeKey, selected }
    })
  }
  const addBatchNodes = () => {
    const selected = batchCandidates.value.filter((candidate) => candidate.selected)
    if (!selected.length) return
    for (const candidate of selected) nodeDraft.value.push({ key: ++nodeKey, peer: candidate.peer, name: '' })
    if (!boundPeersDraft.value.length) boundPeersDraft.value.push(selected[0].peer)
    batchNodesOpen.value = false
    remoteManagementOpen.value = true
  }

  return {
    remoteManagementOpen, openRemoteManagement, closeRemoteManagement,
    nodeDraft, boundPeersDraft, boundPeersDirty, nodeDraftDirty, nodeDraftConflict, nodeDraftCanSave,
    boundIndex, isBound, bindNode, unbindNode, makePrimary, removeNode,
    editingNodeKey, editingNodeAddress, editingNodeName, editingNodeError, editingNodeNameError,
    editNode, cancelEditNode, saveEditedNode,
    addNodeOpen, newNodeAddress, newNodeName, newNodeError, newNodeNameError,
    openAddNode, closeAddNode, addSingleNode,
    batchNodesOpen, batchNodeInput, batchCandidates, batchSelectedCount,
    openBatchNodes, closeBatchNodes, parseBatchNodes, addBatchNodes,
    clearNodesConfirm, stopBlocked, discardNodeDraft, saveNodeDraft, confirmSaveNodeDraft,
    remoteSwitchDisabled, remoteSwitchInfo, setRemoteConnectEnabled, startConfirm, confirmStart,
  }
}
