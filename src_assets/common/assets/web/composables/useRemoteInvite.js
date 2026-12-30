import { onScopeDispose, ref, watch } from 'vue'
import QRCode from 'qrcode'
import { apiPostJson } from '../utils/apiFetch.js'

const endpoint = '/api/remote-connect/invite'
const validInviteId = id => typeof id === 'string' && /^[a-f0-9]{64}$/.test(id)

// One invitation per host. Keep its credential only in this document, never in
// history, storage, the parent frame or a URL. A reload can still follow its public ID.
let paused
let expiryTimer
function forgetPaused() {
  clearTimeout(expiryTimer)
  paused = undefined
}

export function useRemoteInvite(t, say, pin, wasSubmitted = () => false) {
  const { remoteConnect, cancellingInvite, cancelRemoteInvite, issuedInvite } = pin
  const image = ref('')
  const inviteId = ref('')
  const remaining = ref(0)
  const loading = ref(false)
  let current
  let timer
  let generation = 0
  let disposed = false
  let pauseOnArrival = false

  function startClock(invite) {
    clearInterval(timer)
    if (!invite.expires_at) return
    const tick = () => {
      remaining.value = Math.max(0, Math.ceil(invite.expires_at - Date.now() / 1000))
      if (!remaining.value) clear(false)
    }
    timer = setInterval(tick, 1000)
    tick()
  }

  function pause() {
    if (loading.value && !current) {
      pauseOnArrival = true
      return
    }
    if (current?.link && current.expires_at > Date.now() / 1000) {
      forgetPaused()
      // The pending list can still contain the request after the host accepts its PIN.
      paused = { invite: current, image: image.value, submitted: wasSubmitted(current.id) }
      expiryTimer = setTimeout(forgetPaused, current.expires_at * 1000 - Date.now())
      expiryTimer.unref?.()
    }
    clear(false)
  }

  function resume(id) {
    const state = remoteConnect.value
    if (disposed || current || loading.value || !validInviteId(id) || !state.canApproveEnrollment ||
        !state.runtimeStateKnown || !state.running || !state.enabled || state.activeInviteId !== id ||
        pin.activeInviteId.value !== id || cancellingInvite.value) return null
    const saved = paused?.invite.id === id && paused.invite.expires_at > Date.now() / 1000 ? paused : null
    forgetPaused()
    current = saved?.invite || { id }
    inviteId.value = id
    image.value = saved?.image || ''
    startClock(current)
    return { submitted: !!saved?.submitted }
  }

  watch(pin.activeInviteId, id => {
    if (paused && id !== paused.invite.id) forgetPaused()
    if (current && id !== current.id) clear(false)
  })

  function clear(revokeKey = true) {
    generation++
    pauseOnArrival = false
    clearInterval(timer)
    remaining.value = 0
    image.value = ''
    inviteId.value = ''
    loading.value = false
    const id = current?.id
    current = null
    if (revokeKey && id) return cancelRemoteInvite(id)
  }

  // The host may be applying the grant when the client list is polled.
  // An unknown runtime state does not mean that the invitation ended.
  watch(remoteConnect, state => {
    if (!current) return
    if (!state.canApproveEnrollment) return clear()
    if (!state.runtimeStateKnown) return
    if (!state.enabled || !state.running || (state.activeInviteId !== undefined && state.activeInviteId !== current.id)) {
      clear(false)
    }
  })

  async function generate() {
    if (loading.value || current || cancellingInvite.value || pin.activeInviteId.value) return
    const request = ++generation
    loading.value = true
    let invite
    let retained = false
    try {
      invite = await apiPostJson(endpoint, {}, { signal: AbortSignal.timeout(10000) })
      if (request !== generation) return
      if (invite.status !== true || !validInviteId(invite.id) ||
          !invite.link?.startsWith('moonlight://remote-connect#') ||
          !Number.isSafeInteger(invite.expires_at)) throw new Error()
      // Fixed widths round individual modules unevenly in dense invitation codes.
      const qr = await QRCode.toDataURL(invite.link, { scale: 6, margin: 4, errorCorrectionLevel: 'L' })
      if (request !== generation) return
      issuedInvite(invite.id)
      forgetPaused()
      current = invite
      inviteId.value = invite.id
      image.value = qr
      startClock(invite)
      if (pauseOnArrival && current) {
        retained = true
        pause()
      }
    } catch {
      if (request === generation && !disposed) {
        say(t('connections.remote_invite_error'))
        // A lost response can leave an active invitation. Only recover its
        // cancellation handle, never revoke another window's key by guessing.
        if (!validInviteId(invite?.id)) await pin.refreshRemoteResult()
      }
    } finally {
      if (!retained && validInviteId(invite?.id) && current !== invite) {
        if (request === generation) issuedInvite(invite.id)
        const cancelled = await cancelRemoteInvite(invite.id)
        if (!cancelled && !disposed && request !== generation && !current && !loading.value) {
          await pin.refreshRemoteResult()
        }
      }
      if (request === generation) {
        loading.value = false
        pauseOnArrival = false
      }
    }
  }

  async function copy() {
    if (!current?.link) return
    try {
      await navigator.clipboard.writeText(current.link)
      say(t('_common.copied'))
    } catch {
      say(t('apps.copy_failed_permissions'))
    }
  }

  // Leaving a view is not an explicit cancellation.
  onScopeDispose(() => {
    disposed = true
    pause()
  })
  return { image, inviteId, remaining, loading, generate, clear, copy, pause, resume }
}
