import { useNotify } from 'foundation-ui/notify'
import { ref, computed, onUnmounted } from 'vue'
import { requestLogTail } from './useLogs.js'
import { createLogTail } from 'foundation-ui/diagnostics'
import { hostData } from './hostData.js'
import { apiFetch, apiJson } from '../utils/apiFetch.js'

const LOG_REFRESH_INTERVAL = 5000
const STATUS_RESET_DELAY = 5000
const MAX_LOG_DISPLAY_SIZE = 256 * 1024 // Live-view cap; downloads still fetch the complete file
const MAX_RENDERED_LOG_LINES = 2000

/**
 * Creates a delayed status reset helper
 */
const createStatusResetter = (statusRef) => {
  return setTimeout(() => {
    statusRef.value = null
  }, STATUS_RESET_DELAY)
}

/**
 * Wraps an async action with pressed state management
 */
const withPressedState = async (pressedRef, action, autoReset = false) => {
  pressedRef.value = true
  try {
    return await action()
  } finally {
    if (autoReset) {
      setTimeout(() => {
        pressedRef.value = false
      }, STATUS_RESET_DELAY)
    } else {
      pressedRef.value = false
    }
  }
}

/**
 * Troubleshooting composable
 */
export function useTroubleshooting({ fetchLogs = requestLogTail } = {}) {
  const platform = ref('')
  const closeAppPressed = ref(false)
  const closeAppStatus = ref(null)
  const restartPressed = ref(false)
  const boomPressed = ref(false)
  const resetDisplayDevicePressed = ref(false)
  const resetDisplayDeviceStatus = ref(null)
  const logs = ref('Loading...')
  const logOffset = ref(0)
  const logFilter = ref(null)
  const matchMode = ref('contains')
  const ignoreCase = ref(true)
  const logInterval = ref(null)
  const readTail = createLogTail(fetchLogs, {
    max: MAX_LOG_DISPLAY_SIZE,
    onSize: (size) => { logOffset.value = size },
  })

  const actualLogs = computed(() => {
    const lines = logs.value.split('\n')
    if (lines.at(-1) === '') lines.pop()
    if (!logFilter.value) return lines.slice(-MAX_RENDERED_LOG_LINES).join('\n')

    const filter = ignoreCase.value ? logFilter.value.toLowerCase() : logFilter.value
    const filterFn = (() => {
      switch (matchMode.value) {
        case 'exact':
          return (line) => {
            const searchLine = ignoreCase.value ? line.toLowerCase() : line
            return searchLine === filter
          }
        case 'regex':
          try {
            const regex = new RegExp(logFilter.value, ignoreCase.value ? 'i' : '')
            return (line) => regex.test(line)
          } catch {
            return () => false
          }
        default:
          return (line) => {
            const searchLine = ignoreCase.value ? line.toLowerCase() : line
            return searchLine.includes(filter)
          }
      }
    })()

    return lines.filter(filterFn).slice(-MAX_RENDERED_LOG_LINES).join('\n')
  })

  let refreshingLogs = false
  const refreshLogs = async () => {
    if (refreshingLogs) return

    refreshingLogs = true
    try {
      logs.value = await readTail()
    } catch (e) {
      console.error('Failed to refresh logs:', e)
    } finally {
      refreshingLogs = false
    }
  }

  const closeApp = () =>
    withPressedState(closeAppPressed, async () => {
      try {
        const data = await apiJson('/api/apps/close', { method: 'POST' })
        closeAppStatus.value = data.status.toString() === 'true'
        createStatusResetter(closeAppStatus)
      } catch {
        closeAppStatus.value = false
      }
    })

  const restart = () =>
    withPressedState(
      restartPressed,
      async () => {
        try {
          await apiFetch('/api/restart?reason=troubleshooting', { method: 'POST' })
        } catch {}
      },
      true
    )

  const boom = async () => {
    boomPressed.value = true
    try {
      await apiFetch('/api/boom')
    } catch {}
  }

  const resetDisplayDevicePersistence = () =>
    withPressedState(resetDisplayDevicePressed, async () => {
      try {
        const data = await apiJson('/api/reset-display-device-persistence', { method: 'POST' })
        resetDisplayDeviceStatus.value = data.status.toString() === 'true'
        createStatusResetter(resetDisplayDeviceStatus)
      } catch {
        resetDisplayDeviceStatus.value = false
      }
    })

  const copyLogs = async () => {
    try {
      await navigator.clipboard.writeText(actualLogs.value)
    } catch {}
  }

  const copyConfig = async (t) => {
    try {
      const data = await apiJson('/api/config')
      await navigator.clipboard.writeText(JSON.stringify(data, null, 2))
      useNotify().snack(t('troubleshooting.copy_config_success'))
    } catch {
      useNotify().snack(t('troubleshooting.copy_config_error'))
    }
  }

  const reopenSetupWizard = async (t) => {
    try {
      const config = await apiJson('/api/config')
      config.setup_wizard_completed = false

      const saveResponse = await apiFetch('/api/config', {
        method: 'POST',
        body: config,
      })

      if (saveResponse.ok) {
        // the person asked for the setup again: the guide starts from its first step
        try { window.localStorage.removeItem('foundation.guide.web'); window.sessionStorage.removeItem('foundation.guide.dismissed') } catch { /* the guide resumes where it was */ }
        window.location.href = '/'
      } else {
        useNotify().snack(t('troubleshooting.reopen_setup_wizard_error'))
      }
    } catch {
      useNotify().snack(t('troubleshooting.reopen_setup_wizard_error'))
    }
  }

  const loadPlatform = async () => {
    try {
      const data = await hostData.refresh('config')
      platform.value = data.platform || ''
    } catch {}
  }

  const startLogRefresh = () => {
    stopLogRefresh()
    logInterval.value = setInterval(refreshLogs, LOG_REFRESH_INTERVAL)
  }

  const stopLogRefresh = () => {
    if (logInterval.value) {
      clearInterval(logInterval.value)
      logInterval.value = null
    }
  }

  // Pause polling when page is invisible, resume when visible
  const handleVisibilityChange = () => {
    if (document.hidden) {
      stopLogRefresh()
    } else {
      refreshLogs()
      startLogRefresh()
    }
  }

  document.addEventListener('visibilitychange', handleVisibilityChange)

  onUnmounted(() => {
    stopLogRefresh()
    document.removeEventListener('visibilitychange', handleVisibilityChange)
  })

  return {
    platform,
    closeAppPressed,
    closeAppStatus,
    restartPressed,
    boomPressed,
    resetDisplayDevicePressed,
    resetDisplayDeviceStatus,
    logs,
    logOffset,
    logFilter,
    matchMode,
    ignoreCase,
    actualLogs,
    refreshLogs,
    closeApp,
    restart,
    boom,
    resetDisplayDevicePersistence,
    copyLogs,
    copyConfig,
    reopenSetupWizard,
    loadPlatform,
    startLogRefresh,
    stopLogRefresh,
  }
}
