import { ref, computed, onScopeDispose } from 'vue'
import QRCode from 'qrcode'
import { apiFetch, apiJson } from '../utils/apiFetch.js'

export function useQrPair() {
  const qrDataUrl = ref('')
  const qrPin = ref('')
  const qrExpiresAt = ref(0)
  const qrRemaining = ref(0)
  const qrLoading = ref(false)
  const qrError = ref('')
  const qrPaired = ref(false)

  let countdownTimer = null
  let pollTick = 0
  // A response from a closed sheet must not populate the next sheet.
  let generation = 0

  const qrActive = computed(() => qrRemaining.value > 0 && qrDataUrl.value !== '')

  const resetQrDisplay = () => {
    qrDataUrl.value = ''
    qrPin.value = ''
  }

  const stopCountdown = () => {
    if (countdownTimer) {
      clearInterval(countdownTimer)
      countdownTimer = null
    }
  }

  const startCountdown = () => {
    stopCountdown()
    pollTick = 0
    countdownTimer = setInterval(async () => {
      const now = Date.now()
      const remaining = Math.max(0, Math.floor((qrExpiresAt.value - now) / 1000))
      qrRemaining.value = remaining
      if (remaining <= 0) {
        stopCountdown()
        resetQrDisplay()
        return
      }

      // Poll status every 2 ticks
      if (++pollTick % 2 === 0 && !qrLoading.value) {
        const request = generation
        try {
          const data = await apiJson('/api/qr-pair')
          if (request === generation && qrActive.value && data.status === 'paired') {
            stopCountdown()
            resetQrDisplay()
            qrPaired.value = true
          }
        } catch (e) { /* ignore */ }
      }
    }, 1000)
  }

  const generateQrCode = async () => {
    if (qrLoading.value) return
    const request = ++generation
    qrLoading.value = true
    qrError.value = ''
    qrPaired.value = false
    try {
      const data = await apiJson('/api/qr-pair', { method: 'POST' })
      if (request !== generation) return

      if (data.status?.toString() !== 'true') {
        qrError.value = data.error || 'Failed to generate QR code'
        return
      }

      const expiresAt = Date.now() + data.expires_in * 1000
      const image = await QRCode.toDataURL(data.url, {
        width: 280,
        margin: 2,
        color: { dark: '#000000', light: '#ffffff' },
      })

      if (request !== generation) return
      qrPin.value = data.pin
      qrExpiresAt.value = expiresAt
      qrRemaining.value = data.expires_in
      qrDataUrl.value = image
      startCountdown()
    } catch (error) {
      if (request !== generation) return
      console.error('Failed to generate QR pair info:', error)
      qrError.value = 'Network error'
    } finally {
      if (request === generation) qrLoading.value = false
    }
  }

  const cancelQrCode = async () => {
    generation++
    qrLoading.value = false
    stopCountdown()
    resetQrDisplay()
    qrRemaining.value = 0
    try {
      await apiFetch('/api/qr-pair/cancel', { method: 'POST' })
    } catch (e) {
      // Best-effort cancel, ignore network errors
    }
  }

  onScopeDispose(() => {
    generation++
    stopCountdown()
  })

  return {
    qrDataUrl,
    qrPin,
    qrRemaining,
    qrLoading,
    qrError,
    qrPaired,
    qrActive,
    generateQrCode,
    cancelQrCode,
  }
}
