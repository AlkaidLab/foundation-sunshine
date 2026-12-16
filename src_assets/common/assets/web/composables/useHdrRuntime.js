import { computed, ref, toValue, watch } from 'vue'
import { apiFetch } from '../utils/apiFetch.js'
import { hdrOf } from './useCodecFormat.js'

// What the host reports about HDR right now (/api/runtime/hdr): the pipelines of the streams in progress. The page shows one state: streaming in HDR, fallen back to SDR, unavailable (with the
// reason), or ready. Polled while the page is open and visible; nothing is guessed: no report is "unknown".
export function useHdrRuntime({ enabled, config }) {
  const status = ref(null)
  const loaded = ref(false)
  const pipeline = computed(() => { const list = status.value?.pipelines ?? []; return list.find((p) => p.hdr_mode !== 'sdr') ?? list[0] ?? null })
  const allowed = computed(() => hdrOf(toValue(config)))

  const view = computed(() => {
    if (!loaded.value) return { state: 'unknown', reason: '' }
    if (!allowed.value) return { state: 'off', reason: '' }
    const p = pipeline.value
    if (!status.value?.available || !p) return { state: 'idle', reason: '' }
    if (p.hdr_mode === 'sdr') return { state: 'fallback', reason: p.analysis_failure_reason === 'encoder_unsupported' ? 'encoder' : p.analysis_failure_reason === 'format_unsupported' ? 'codec' : '' }
    return { state: 'running', reason: '', mode: String(p.hdr_mode || '').toUpperCase() }
  })

  watch(enabled, (canRead, _, onCleanup) => {
    status.value = null
    loaded.value = false
    if (!canRead) return

    const controller = new AbortController()
    const { signal } = controller
    let timer
    let refreshing = false

    async function poll() {
      if (document.hidden || signal.aborted || refreshing) return
      clearTimeout(timer)
      refreshing = true
      try {
        const response = await apiFetch('/api/runtime/hdr', { signal })
        if (!response.ok) throw new Error(`HTTP ${response.status}`)
        const data = await response.json()
        if (!signal.aborted) status.value = data
      } catch {
        if (!signal.aborted) status.value = { available: false, pipelines: [] }
      } finally {
        refreshing = false
        if (!signal.aborted) {
          loaded.value = true
          timer = setTimeout(poll, pipeline.value ? 3000 : 10000)
        }
      }
    }

    document.addEventListener('visibilitychange', poll)
    onCleanup(() => {
      controller.abort()
      clearTimeout(timer)
      document.removeEventListener('visibilitychange', poll)
    })
    void poll()
  }, { immediate: true })
  return { status, loaded, view, pipeline }
}
