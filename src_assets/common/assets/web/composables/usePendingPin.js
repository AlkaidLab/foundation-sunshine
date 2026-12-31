import { computed, ref, watch } from 'vue'
import { createPairingPending } from 'foundation-ui/vue'
import { pinTarget, requestsForInvite } from '../utils/pairing.js'
import { apiJson } from '../utils/apiFetch.js'

// An invitation can coexist with unrelated LAN requests. Only the host knows
// which waiting socket arrived through its temporary address.
export function usePendingPin(active, inviteId, pin, name) {
  const requests = ref([])
  const selectedId = ref('')
  const selected = computed(() => requests.value.find(r => r.id === selectedId.value))
  let picking = false
  function choose(request) {
    // Keep an automatic selection as long as its request lives. After it
    // disappears, require a deliberate choice even across an empty poll.
    picking = !request && (picking || !!selectedId.value || requests.value.length > 1)
    if ((request?.id || '') === selectedId.value) return
    pin.value = ''
    name.value = request?.device_name || ''
    selectedId.value = request?.id || ''
  }

  watch([active, inviteId], ([open, invitation], _, cleanup) => {
    requests.value = []
    picking = false
    selectedId.value = ''
    pin.value = ''
    name.value = ''
    if (!open) return

    const controller = new AbortController()
    // The shared poller keeps only standard GameStream display fields.
    let details = new Map()
    const pending = createPairingPending({
      hostApi: {
        async getJson(path) {
          const data = await apiJson(path, { signal: controller.signal })
          const requests = requestsForInvite(data.requests, invitation)
          details = new Map(requests.map(row => [row.id, { source: row.source, inviteId: row.invite_id }]))
          return { ...data, requests }
        },
      },
    })
    const unwatch = watch(pending.requests, (list) => {
      requests.value = list.map(row => ({ ...row, ...details.get(row.id) }))
      choose(pinTarget(requests.value, selectedId.value, picking))
    })
    pending.start()
    cleanup(() => {
      unwatch()
      pending.stop()
      controller.abort()
    })
  }, { immediate: true })
  return { requests, selected, choose }
}
