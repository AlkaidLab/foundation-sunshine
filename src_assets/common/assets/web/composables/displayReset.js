import { apiJson } from '../utils/apiFetch.js'

// A prior host only returned a property-tree boolean encoded as a string.
export async function requestDisplayReset() {
  try {
    const data = await apiJson('/api/reset-display-device-persistence', { method: 'POST' })
    if (data?.result === 'pending' || data?.result === 'busy') return data.result
    if (data?.result != null) return data.result === 'completed' ? 'success' : 'error'
    return data?.status === true || data?.status === 'true' ? 'success' : 'error'
  } catch (error) {
    return error?.data?.result === 'busy' ? 'busy' : 'error'
  }
}

export function displayResetNote(result, t) {
  if (!result) return ''
  const text = t('troubleshooting.reset_display_device_' + result + '_windows')
  return { text, tone: result === 'success' || result === 'pending' ? 'info' : 'error' }
}
