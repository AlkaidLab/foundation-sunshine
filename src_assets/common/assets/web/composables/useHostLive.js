import { onBeforeUnmount, ref, watch } from 'vue'
import { apiFetch, apiPostJson } from '../utils/apiFetch.js'
import { pickPerf } from '../utils/homeData.js'

const CONSUMER = 'web-home'
const LEASE_MS = 10000

// What the last visit of a page that asks to `keep` saw (stale-while-revalidate): the next visit starts from it, so the page is drawn from the host's last answers in its first frame
// and the polls below replace them in place. The session is part of it, or a page opened while a stream runs would be drawn idle and redrawn.
const last = { local: null, sessions: [], perf: null, hdr: null, mic: null, vdd: null, system: null }

/**
 * Authenticated remote browsers can read sessions. Performance, system load and HDR calibration polling also
 * require the localhost capability from the current sessions response.
 *  - sessions: /api/runtime/sessions every 2 s, every second while a session is running; the numbers of the session
 *    come from /api/perf/current, whose frame rates are only collected while a lease is held (renewed every 5 s,
 *    released when the session ends or the page closes).
 *  - hdr (hdr-calibration), mic (microphone/status), vdd (vdd/status): every 10 s, only for the tiles that are placed.
 * `want` returns the ids of the tiles that are on the page. `keep` starts from the answers of the last visit of a page that kept them and keeps its own for the next.
 */
export function useHostLive({ want, platform, keep = false }) {
  const from = keep ? last : { local: null, sessions: [], perf: null, hdr: null, mic: null, vdd: null, system: null }
  const local = ref(from.local)
  const sessions = ref(from.sessions)
  const perf = ref(from.perf)
  const hdr = ref(from.hdr)
  const mic = ref(from.mic)
  const vdd = ref(from.vdd)
  // CPU, GPU and memory of the host (/api/runtime/system); a host without the route (404) or a remote browser (403) leaves it null
  const system = ref(from.system)
  const save = () => { if (keep) Object.assign(last, { local: local.value, sessions: sessions.value, perf: perf.value, hdr: hdr.value, mic: mic.value, vdd: vdd.value, system: system.value }) }
  if (keep) watch([local, sessions, perf, hdr, mic, vdd, system], save, { flush: 'sync' })
  let sysTimer = 0
  let sysOff = false
  let timer = 0
  let auxTimer = 0
  let leaseAt = 0
  let leased = false
  let closed = false
  let runtimeAllowed = false
  let runtimeGeneration = 0
  const canPollLocal = () => runtimeAllowed && !closed && !document.hidden

  const get = async (path) => {
    const response = await apiFetch(path)
    if (response.status === 403 || response.status === 401) return { forbidden: true }
    if (!response.ok) return { error: true }
    return { data: await response.json().catch(() => null) }
  }

  async function release() {
    if (!leased || !runtimeAllowed) return
    leased = false
    try { await apiPostJson('/api/perf/frame-rates', { consumer_id: CONSUMER, enabled: false, lease_ms: 1000 }) } catch { /* lease expires by itself */ }
  }
  async function lease() {
    if (Date.now() - leaseAt < 5000) return
    leaseAt = Date.now()
    try {
      await apiPostJson('/api/perf/frame-rates', { consumer_id: CONSUMER, enabled: true, lease_ms: LEASE_MS })
      leased = runtimeAllowed
      if (!canPollLocal()) await release()
    } catch { leaseAt = Date.now() + 55000 /* fps falls back to the latency window; a refusal is not asked again every 5 s */ }
  }

  function setRuntimeAllowed(allowed) {
    const changed = runtimeAllowed !== allowed
    if (changed) runtimeGeneration += 1
    runtimeAllowed = allowed
    local.value = allowed
    if (!allowed) {
      leased = false
      leaseAt = 0
      sysOff = false
      perf.value = null
      hdr.value = null
      system.value = null
    } else if (changed) {
      void refreshHdrCalibration().catch(() => {})
      if (!sysTimer) sysTimer = setTimeout(sysTick, 0)
    }
  }

  async function tick() {
    let next = 2000
    if (!document.hidden) {
      try {
        const s = await get('/api/runtime/sessions')
        if (closed) return
        if (s.forbidden) {
          setRuntimeAllowed(false)
          sessions.value = []
        } else if (s.data) {
          setRuntimeAllowed(s.data.local_runtime_allowed === true)
          sessions.value = Array.isArray(s.data.sessions) ? s.data.sessions : []
        }
        if (sessions.value.length) {
          next = 1000
          const ids = want()
          if (s.data && canPollLocal() && (ids.has('latency') || ids.has('bitrate') || ids.has('fps') || ids.has('session'))) {
            await lease()
            if (canPollLocal()) {
              const p = await get('/api/perf/current')
              if (canPollLocal() && p.data) perf.value = pickPerf(p.data, sessions.value[0]?.session_id)
            }
          }
        } else {
          perf.value = null
          await release()
        }
      } catch { /* host busy: try again next round */ }
    }
    if (!closed) timer = setTimeout(tick, next)
  }

  async function refreshHdrCalibration() {
    if (!canPollLocal() || !want().has('hdr')) return
    const generation = runtimeGeneration
    const r = await get('/api/runtime/hdr-calibration')
    if (canPollLocal() && generation === runtimeGeneration) hdr.value = r.data?.supported ? r.data : null
  }

  async function aux() {
    if (!document.hidden) {
      const ids = want()
      const jobs = []
      if (ids.has('hdr')) jobs.push(refreshHdrCalibration())
      if (ids.has('mic')) jobs.push(get('/api/microphone/status').then((r) => { mic.value = r.data && r.data.state !== 'unsupported' ? r.data : null }))
      if (ids.has('vdd') && platform() === 'windows') jobs.push(get('/api/vdd/status').then((r) => { vdd.value = r.data ? (r.data.data || r.data) : null }))
      await Promise.allSettled(jobs)
    }
  }

  async function sysTick() {
    if (canPollLocal() && !sysOff) {
      const ids = want()
      if (ids.has('cpu') || ids.has('gpu') || ids.has('memory')) {
        const generation = runtimeGeneration
        try {
          const r = await get('/api/runtime/system')
          if (runtimeAllowed && !closed && generation === runtimeGeneration) {
            if (r.forbidden || r.error || r.data) system.value = r.data?.supported ? r.data : null
            if (r.forbidden || (r.data && !r.data.supported)) sysOff = true
          }
        } catch { /* try again next round */ }
      }
    }
    sysTimer = !closed && runtimeAllowed && !sysOff ? setTimeout(sysTick, 3000) : 0
  }

  const onHide = () => { if (document.hidden) void release() }
  timer = setTimeout(tick, 0)
  void aux()
  auxTimer = setInterval(aux, 10000)
  document.addEventListener('visibilitychange', onHide)
  window.addEventListener('pagehide', release)
  onBeforeUnmount(() => {
    closed = true
    save()
    clearTimeout(timer)
    clearInterval(auxTimer)
    clearTimeout(sysTimer)
    document.removeEventListener('visibilitychange', onHide)
    window.removeEventListener('pagehide', release)
    void release()
  })

  return { local, sessions, perf, hdr, mic, vdd, system, refreshAux: aux }
}
