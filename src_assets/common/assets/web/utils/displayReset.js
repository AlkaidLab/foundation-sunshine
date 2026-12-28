import { apiJson } from './apiFetch.js'

// Both Web UI entry points must distinguish an accepted reset from a
// completed one. The host's property tree also encodes booleans as strings.
export async function resetDisplay() {
  try {
    const data = await apiJson('/api/reset-display-device-persistence', { method: 'POST' })
    if (String(data.pending) === 'true') return 'pending'
    if (String(data.status) === 'true') return 'success'
  } catch {
    // Show the same failure message for an unavailable host.
  }
  return 'error'
}

export const displayResetMessage = {
  pending: 'troubleshooting.reset_display_device_pending_windows',
  success: 'troubleshooting.reset_display_device_success_windows',
  error: 'troubleshooting.reset_display_device_error_windows',
}
