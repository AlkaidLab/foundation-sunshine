// Small pure rules of the clients page.

export const PIN_LENGTH = 4

// Only saved bindings and startup overrides are usable by the running service.
export function invitePrerequisite(state, loaded) {
  if (!loaded) return { reason: 'remote_access_unavailable', retry: true }
  if (!state.canApproveEnrollment) return { reason: 'remote_invite_panel_only' }
  if (state.enabledOverridden && !state.enabled) return { reason: 'remote_access_switch_override' }
  if (!state.peerOverridden && !state.customPeers?.length) {
    return state.savedPeers?.length
      ? { reason: 'remote_custom_bind_required', step: 2, action: 'remote_custom_bound_title' }
      : { reason: 'remote_invite_add_peer', step: 1, action: 'remote_custom_add_nodes' }
  }
  if (!state.enabled && !state.credentialsConfigured) return { reason: 'remote_access_needs_credentials' }
  if (state.applyPending) return { reason: 'remote_service_applying', retry: true }
  if (!state.enabled) return { reason: 'remote_invite_enable', step: 3, action: 'remote_access_title' }
  if (!state.runtimeStateKnown) return { reason: 'remote_access_unavailable', retry: true }
  if (!state.running) return { reason: 'remote_access_starting', retry: true }
  return null
}

// A provider is a host-supplied display name. Never infer it from an IP or a device name.
export function pairingSource(source, t) {
  const overlay = source?.kind === 'overlay'
  const label = overlay ? (source.invited ? t('connections.pin_source_invite') : t('connections.pin_source_overlay'))
    : source?.kind === 'lan' ? t('connections.pin_source_lan') : t('connections.pin_source_unknown')
  const ip = source?.ip && (overlay ? t('connections.pin_source_virtual_ip') + ' ' + source.ip : source.ip)
  return [label, overlay && source.provider, ip].filter(Boolean).join(' · ')
}

export function approvalsForInvite(clients, inviteId) {
  return inviteId ? clients.filter(client => client.remoteEnrollment?.inviteId === inviteId) : []
}

// The invitation key is supplied by the host, never inferred from names.
export function requestsForInvite(list, inviteId) {
  return inviteId ? list.filter(request => request.invite_id === inviteId) : list
}

export function pinTarget(list, selectedId, picking = false) {
  if (picking) return null
  if (selectedId) return list.find(request => request.id === selectedId) || null
  return list.length === 1 ? list[0] : null
}

/** The pairing form can be sent: a full PIN and a device name. */
export function canSubmitPairing(pin, name, length = PIN_LENGTH) {
  return /^[0-9]+$/.test(pin) && pin.length === length && String(name ?? '').trim().length > 0
}

/** State of a paired client for its row: 'streaming' | 'disabled' | 'allowed'. */
export function clientState(client) {
  if (client?.enabled === false) return 'disabled'
  return client?.streaming ? 'streaming' : 'allowed'
}

/** Keys of the brightness fields whose value is outside the allowed range (manual mode only). */
export function brightnessErrors(client, fields) {
  if (!client || client.hdrBrightnessMode !== 'manual') return []
  return fields.filter((f) => {
    const v = Number(client[f.key])
    return !Number.isFinite(v) || v < f.min || v > f.max
  }).map((f) => f.key)
}

/** Whether the device settings can be saved. */
export function canSaveDevice(client, fields) {
  return !!client && String(client.name ?? '').trim().length > 0 && brightnessErrors(client, fields).length === 0
}
