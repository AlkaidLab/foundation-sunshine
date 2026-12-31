import { computed, onBeforeUnmount, onMounted, ref, shallowRef, watch } from 'vue'
import { apiJson } from '../utils/apiFetch.js'

const connected = { key: 'connections.remote_peer_connected', tone: 'ok' }
const connecting = { key: 'connections.remote_peer_connecting', tone: 'info', pending: true }
const retrying = { ...connecting, tone: 'warn', lastFailure: true, failed: true }
const disconnected = { key: 'connections.remote_peer_disconnected', tone: 'error', failed: true }
const readTimeoutMs = 5000
const queryCodes = new Set([
  'core_unreachable', 'timeout', 'protocol', 'unsupported', 'rpc_error',
  'owner_mismatch', 'unavailable', 'target_changed',
])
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
  const queryFailure = ref('')
  const startupPeer = computed(() => {
    if (!host.value?.peerOverridden) {
      return null
    }
    const peer = results.value.keys().next().value
    return peer && peer !== boundPeersDraft.value[0] ? peer : null
  })
  const peerStatuses = computed(() => new Map(
    [...results.value].filter(([peer, status]) => status && (boundPeersDraft.value.includes(peer) || peer === startupPeer.value))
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
  let awaitingStartup = false
  watch([host, visible, loading, remoteConnectSaving], ([state, shown, refreshing, saving], [previous], onCleanup) => {
    if (!state?.enabled || !state.running || !state.runtimeStateKnown ||
        state.applyPending || (!state.customPeers.length && !state.peerOverridden)) {
      results.value = new Map()
      queryFailure.value = ''
      awaitingStartup = false
      return
    }
    const started = previous && (!previous.enabled || !previous.running || previous.applyPending ||
      !previous.runtimeStateKnown || previous.peerOverridden !== state.peerOverridden ||
      previous.customPeers.length !== state.customPeers.length ||
      previous.customPeers.some((peer, i) => peer !== state.customPeers[i]))

    if (started) {
      results.value = new Map()
      queryFailure.value = ''
      awaitingStartup = true
    }
    // Hiding cancels the read, but does not invalidate the confirmed snapshot.
    // A failed list refresh or save can finish with the same host object.
    if (!shown || refreshing || saving) {
      return
    }
    let activeController
    let retryTimer
    let deadlineTimer
    let retired = false
    onCleanup(() => {
      retired = true
      activeController?.abort()
      clearTimeout(retryTimer)
      clearTimeout(deadlineTimer)
    })

    const needsFollowUp = () => {
      if (awaitingStartup && !results.value.size) {
        return state.peerOverridden || state.customPeers.some((peer) => boundPeersDraft.value.includes(peer))
      }
      return [...results.value].some(([peer, status]) =>
        (peer === startupPeer.value || boundPeersDraft.value.includes(peer)) && (status?.pending || (awaitingStartup && !status)))
    }

    async function read(allowRetry) {
      if (retired || document.hidden) {
        return
      }
      if (!allowRetry) {
        const pending = needsFollowUp()
        awaitingStartup = false
        if (!pending) {
          return
        }
      }
      // A timed-out read must not cancel its follow-up.
      const controller = new AbortController()
      activeController = controller
      const { signal } = controller
      deadlineTimer = setTimeout(() => controller.abort(), readTimeoutMs)
      const data = await apiJson('/api/remote-connect/peers', { cache: 'no-store', signal }).catch(() => null)
      clearTimeout(deadlineTimer)
      activeController = undefined
      if (retired || document.hidden) {
        return
      }
      const answered = !signal.aborted && data?.status === true
      const known = answered && data.known === true && Array.isArray(data.peers)
      const next = new Map()
      queryFailure.value = ''
      if (known) {
        // The RPC list is in applied binding order, including a temporary primary.
        for (const [index, entry] of data.peers.entries()) {
          const startupPrimary = state.peerOverridden && index === 0
          if (typeof entry?.peer === 'string' && entry.peer && (startupPrimary || state.customPeers.includes(entry.peer))) {
            const status = peerStatus(entry)
            if (!status && results.value.get(entry.peer) === connected) {
              // A partial reply can leave a single binding without a fresh state.
              queryFailure.value = 'unavailable'
              next.set(entry.peer, connected)
            } else {
              next.set(entry.peer, status)
            }
          }
        }
      } else if (!answered) {
        queryFailure.value = signal.aborted ? 'request_timeout' : 'request_failed'
      } else {
        queryFailure.value = queryCodes.has(data.failure) ? data.failure : 'unavailable'
      }
      // A failed read cannot establish a disconnection. Keep only confirmed
      // connections, with the error banner identifying the stale snapshot.
      if (!known && queryFailure.value !== 'target_changed') {
        for (const [peer, status] of results.value) {
          next.set(peer, status === connected ? connected : null)
        }
      }
      results.value = next
      if (allowRetry && needsFollowUp()) {
        if (awaitingStartup) queryFailure.value = ''
        retryTimer = setTimeout(() => read(false), 3000)
      } else {
        awaitingStartup = false
      }
    }
    void read(true)
  })

  return { peerStatuses, peerFailure, peerFailureKey, queryFailure, startupPeer, visible }
}
