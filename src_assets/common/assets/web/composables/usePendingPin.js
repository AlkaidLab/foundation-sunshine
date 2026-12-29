import { computed, ref, watch } from 'vue'
import { createPairingPending } from 'foundation-ui/vue'
import { pinTarget } from '../utils/pairing.js'
import { apiJson } from '../utils/apiFetch.js'

export function usePendingPin(active, pin, name) {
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

  watch(active, (open, _, cleanup) => {
    requests.value = []
    picking = false
    selectedId.value = ''
    pin.value = ''
    name.value = ''
    if (!open) return

    const controller = new AbortController()
    const pending = createPairingPending({
      hostApi: {
        getJson: path => apiJson(path, { signal: controller.signal }),
      },
    })
    const unwatch = watch(pending.requests, (list) => {
      requests.value = list
      choose(pinTarget(list, selectedId.value, picking))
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
