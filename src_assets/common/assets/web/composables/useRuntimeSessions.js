import { onBeforeUnmount, ref } from 'vue'
import { apiFetch } from '../utils/apiFetch.js'

// The live sessions of the host, for pages that show one line about them. /api/runtime/sessions answers only on the
// host itself: a 403 stops the polling (nothing is faked), the page keeps whatever it last saw. One request every
// five seconds while the page is open; nothing is asked while the tab is hidden.
export function useRuntimeSessions(intervalMs = 5000) {
  const sessions = ref([])
  let timer = 0
  let closed = false
  let reading = false
  let queued = false

  async function tick() {
    if (closed || document.hidden) return
    clearTimeout(timer)
    if (reading) { queued = true; return }
    reading = true
    try {
      const response = await apiFetch('/api/runtime/sessions')
      if (response.status === 403 || response.status === 401) {
        closed = true
        sessions.value = []
        return
      }
      if (response.ok) {
        const data = await response.json().catch(() => null)
        if (!closed && Array.isArray(data?.sessions)) sessions.value = data.sessions
      }
    } catch { /* the host is busy: the next round retries */ } finally {
      reading = false
      if (!closed && !document.hidden) timer = setTimeout(tick, queued ? 0 : intervalMs)
      queued = false
    }
  }

  const visibility = () => { if (document.hidden) clearTimeout(timer); else void tick() }
  document.addEventListener('visibilitychange', visibility)
  timer = setTimeout(tick, 0)
  onBeforeUnmount(() => {
    closed = true
    document.removeEventListener('visibilitychange', visibility)
    clearTimeout(timer)
  })
  return { sessions, refresh: tick }
}
