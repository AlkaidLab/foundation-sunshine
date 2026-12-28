import { computed, onBeforeUnmount, onMounted, ref, shallowRef, watch } from 'vue'
import { apiJson } from '../utils/apiFetch.js'

const connected = { key: 'connections.remote_peer_connected', tone: 'ok' }
const connecting = { key: 'connections.remote_peer_connecting', tone: 'info', pending: true }
const retrying = { ...connecting, tone: 'warn', lastFailure: true, failed: true }
const disconnected = { key: 'connections.remote_peer_disconnected', tone: 'error', failed: true }
const unknown = { key: 'connections.remote_access_state_unknown', tone: 'neutral' }
const readTimeoutMs = 5000
// The hint follows the failure code the host reported, most specific first.
const failureKeys = {
  handshake_closed: 'connections.remote_peer_failure_secure_mode',
  refused: 'connections.remote_peer_failure_refused',
  timeout: 'connections.remote_peer_failure_timeout',
}
const genericFailureKey = 'connections.remote_peer_failure_hint'

function peerStatus(entry) {
  switch (entry?.state) {
    case 'connected': return { ...connected, failure: null }
    case 'connecting': return { ...(entry.error ? retrying : connecting), failure: entry.error || null }
    case 'disconnected': return { ...disconnected, failure: entry.error || null }
    default: return unknown
  }
}

// Only the remote connection page owns these reads. Draft edits change which
// rows can show a result, never the set of peers queried on the host.
export function useRemotePeerStatus(pin, boundPeersDraft) {
  const { remoteConnect, remoteConnectLoaded, remoteConnectSaving, loading, refreshClients } = pin
  const visible = ref(false)
  const host = computed(() => remoteConnectLoaded.value ? remoteConnect.value : null)
  const results = shallowRef(new Map())
  const peerStatuses = computed(() => new Map(
    [...results.value].filter(([peer]) => boundPeersDraft.value.includes(peer))
  ))
  const peerFailure = computed(() => [...peerStatuses.value.values()].some(
    (status) => status.failed
  ))
  const peerFailureKey = computed(() => {
    const codes = [...peerStatuses.value.values()].filter((status) => status.failed).map((status) => status.failure)
    for (const [code, key] of Object.entries(failureKeys)) {
      if (codes.includes(code)) return key
    }
    return genericFailureKey
  })

  const visibilityChanged = () => {
    visible.value = !document.hidden
    if (visible.value && !remoteConnectSaving.value) {
      void refreshClients()
    }
  }
  onMounted(() => {
    document.addEventListener('visibilitychange', visibilityChanged)
    visibilityChanged()
  })
  onBeforeUnmount(() => document.removeEventListener('visibilitychange', visibilityChanged))

  // usePin replaces the snapshot only for an accepted list or save response.
  // Starting a refresh or save invalidates both the read and its one follow-up.
  watch([host, visible, loading, remoteConnectSaving], ([state, shown, refreshing, saving], [previous, , , wasSaving], onCleanup) => {
    if (!shown || refreshing || !state?.enabled || !state.running || !state.runtimeStateKnown ||
        state.applyPending || !state.customPeers.length) {
      results.value = new Map()
      return
    }
    // A finished save resumes the read its start cancelled, even when the host snapshot is unchanged.
    const resumed = wasSaving && !saving
    if (saving || (state === previous && !resumed)) {
      return
    }
    const started = previous && (!previous.enabled || !previous.running || previous.applyPending ||
      previous.customPeers.length !== state.customPeers.length ||
      previous.customPeers.some((peer, i) => peer !== state.customPeers[i]))

    // A resumed read keeps the previous results on screen until the new answer arrives.
    if (!resumed) results.value = new Map()
    const controller = new AbortController()
    const { signal } = controller
    let retryTimer
    let deadlineTimer
    onCleanup(() => {
      controller.abort()
      clearTimeout(retryTimer)
      clearTimeout(deadlineTimer)
    })

    const needsFollowUp = () => [...peerStatuses.value.values()].some((status) =>
      status.pending || (started && status.key === unknown.key))

    async function read(allowRetry) {
      if (signal.aborted || document.hidden || (!allowRetry && !needsFollowUp())) {
        return
      }
      // The host bounds its own read. This only retires a request it never answered.
      let expired = false
      deadlineTimer = setTimeout(() => {
        expired = true
        controller.abort()
      }, readTimeoutMs)
      const data = await apiJson('/api/remote-connect/peers', { cache: 'no-store', signal }).catch(() => null)
      clearTimeout(deadlineTimer)
      if (!expired && (signal.aborted || document.hidden)) {
        return
      }
      const known = data?.status === true && data.known === true && Array.isArray(data.peers)
      const next = new Map()
      for (const peer of state.customPeers) {
        const entry = known && data.peers.find((item) => item?.peer === peer)
        // A known list is authoritative, including when a startup override is in use.
        if (entry || (!known && !state.peerOverridden)) {
          next.set(peer, peerStatus(entry))
        }
      }
      results.value = next
      if (allowRetry && data?.status === true && needsFollowUp()) {
        retryTimer = setTimeout(() => read(false), 3000)
      }
    }
    void read(true)
  })

  return { peerStatuses, peerFailure, peerFailureKey, visible }
}
