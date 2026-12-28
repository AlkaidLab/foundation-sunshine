import { computed, onBeforeUnmount, onMounted, ref, shallowRef, watch } from 'vue'
import { apiJson } from '../utils/apiFetch.js'

const connected = { key: 'connections.remote_peer_connected', tone: 'ok' }
const connecting = { key: 'connections.remote_peer_connecting', tone: 'info', pending: true }
const retrying = { ...connecting, tone: 'warn', lastFailure: true, failed: true }
const disconnected = { key: 'connections.remote_peer_disconnected', tone: 'error', failed: true }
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
    case 'connected': return connected
    case 'connecting': return entry.error ? { ...retrying, failure: entry.error } : connecting
    // EasyTier also reports disconnected while the first attempt is queued.
    case 'disconnected': return entry.error ? { ...disconnected, failure: entry.error } : connecting
    default: return null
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
    if (!shown || !state?.enabled || !state.running || !state.runtimeStateKnown ||
        state.applyPending || !state.customPeers.length) {
      results.value = new Map()
      return
    }
    // A finished save resumes the read its start cancelled, even when the host snapshot is unchanged.
    const resumed = wasSaving && !saving
    if (refreshing || saving || (state === previous && !resumed)) {
      return
    }
    const started = previous && (!previous.enabled || !previous.running || previous.applyPending ||
      !previous.runtimeStateKnown || previous.peerOverridden !== state.peerOverridden ||
      previous.customPeers.length !== state.customPeers.length ||
      previous.customPeers.some((peer, i) => peer !== state.customPeers[i]))

    if (started) {
      results.value = new Map()
    }
    const controller = new AbortController()
    const { signal } = controller
    let retryTimer
    let deadlineTimer
    let retired = false
    onCleanup(() => {
      retired = true
      controller.abort()
      clearTimeout(retryTimer)
      clearTimeout(deadlineTimer)
    })

    // An empty badge during startup can still need one follow-up.
    const pendingPeers = []
    const needsFollowUp = () => pendingPeers.some((peer) => boundPeersDraft.value.includes(peer))

    async function read(allowRetry) {
      if (retired || document.hidden || (!allowRetry && !needsFollowUp())) {
        return
      }
      // The host bounds its own read. This only retires a request it never answered.
      deadlineTimer = setTimeout(() => controller.abort(), readTimeoutMs)
      const data = await apiJson('/api/remote-connect/peers', { cache: 'no-store', signal }).catch(() => null)
      clearTimeout(deadlineTimer)
      if (retired || document.hidden) {
        return
      }
      const answered = !signal.aborted && data?.status === true
      const known = answered && data.known === true && Array.isArray(data.peers)
      const next = new Map()
      for (const peer of state.customPeers) {
        const entry = known && data.peers.find((item) => item?.peer === peer)
        // With a startup override, saved peers may be absent from the applied list.
        if (known && !entry) {
          continue
        }
        const status = peerStatus(entry)
        if (status) {
          next.set(peer, status)
        } else if (results.value.get(peer) === connected) {
          // An unreadable snapshot says nothing about the last confirmed connection.
          next.set(peer, connected)
        }
        const awaitingStartup = started && !status && (known || !state.peerOverridden)
        if (allowRetry && (status?.pending || awaitingStartup)) {
          pendingPeers.push(peer)
        }
      }
      results.value = next
      if (allowRetry && answered && needsFollowUp()) {
        retryTimer = setTimeout(() => read(false), 3000)
      }
    }
    void read(true)
  })

  return { peerStatuses, peerFailure, peerFailureKey, visible }
}
