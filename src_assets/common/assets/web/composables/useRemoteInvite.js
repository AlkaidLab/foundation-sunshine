import { onScopeDispose, ref, watch } from 'vue'
import QRCode from 'qrcode'
import { apiPostJson } from '../utils/apiFetch.js'

const endpoint = '/api/remote-connect/invite'
const validInviteId = id => typeof id === 'string' && /^[a-f0-9]{64}$/.test(id)

export function useRemoteInvite(t, say, pin, handingOver = () => false) {
  const { remoteConnect, cancellingInvite, cancelRemoteInvite, issuedInvite } = pin
  const image = ref('')
  const inviteId = ref('')
  const remaining = ref(0)
  const loading = ref(false)
  let current
  let timer
  let generation = 0
  let disposed = false

  function clear(revokeKey = true) {
    generation++
    clearInterval(timer)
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
    if (loading.value || current || cancellingInvite.value) return
    const request = ++generation
    loading.value = true
    let invite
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
      current = invite
      inviteId.value = invite.id
      image.value = qr
      const tick = () => {
        if (request !== generation) return
        remaining.value = Math.max(0, Math.ceil(current.expires_at - Date.now() / 1000))
        if (!remaining.value) clear(false)
      }
      timer = setInterval(tick, 1000)
      tick()
    } catch {
      if (request === generation) {
        say(t('connections.remote_invite_error'))
        // A lost response can leave an active invitation. Only recover its
        // cancellation handle, never revoke another window's key by guessing.
        if (!validInviteId(invite?.id)) await pin.refreshRemoteResult()
      }
    } finally {
      if (validInviteId(invite?.id) && current !== invite) {
        if (request === generation) issuedInvite(invite.id)
        const cancelled = await cancelRemoteInvite(invite.id)
        if (!cancelled && !disposed && request !== generation && !current && !loading.value) {
          await pin.refreshRemoteResult()
        }
      }
      if (request === generation) loading.value = false
    }
  }

  async function copy() {
    if (!current) return
    try {
      await navigator.clipboard.writeText(current.link)
      say(t('_common.copied'))
    } catch {
      say(t('apps.copy_failed_permissions'))
    }
  }

  // Navigation must not cut off an in-flight PIN or approval. The next
  // page can still withdraw the invitation through the host's public ID.
  onScopeDispose(() => {
    disposed = true
    clear(!handingOver(current?.id))
  })
  return { image, inviteId, remaining, loading, generate, clear, copy }
}
