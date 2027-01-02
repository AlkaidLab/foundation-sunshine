const MAX_PEER_LENGTH = 320

// Catalogue order matters. The host returns the name map in address order.
export const peerCatalogueChanged = (nodes, savedPeers, savedNames) =>
  nodes.length !== savedPeers.length || nodes.some(({ peer, name }, index) =>
    peer !== savedPeers[index] || name.trim() !== (savedNames[peer] ?? ''))

// The host (peer_name.h) compares names by folding ASCII upper case only.
export const peerNameKey = (name) => name.trim().replace(/[A-Z]/g, (character) => character.toLowerCase())

const validHostname = (hostname) => {
  const mapped = hostname.replace(/[\u3002\uff0e\uff61]/g, '.')
  const input = mapped.endsWith('.') ? mapped.slice(0, -1) : mapped
  if (!input || input.length > 253) return null

  let normalized = input
  if (/[^\x00-\x7f]/.test(input)) {
    try {
      normalized = new URL('http://' + input).hostname
    } catch {
      return null
    }
  }
  if (!normalized || normalized.length > 253 || /[^\x00-\x7f]/.test(normalized)) return null

  const labels = normalized.split('.')
  if (labels.some((label) => !label || label.length > 63 || label.startsWith('-') || label.endsWith('-') || !/^[a-z0-9-]+$/i.test(label))) return null
  return normalized.toLowerCase()
}

const validIpv6 = (host) => {
  try {
    const parsed = new URL('http://' + host + ':11010')
    if (!parsed.hostname.startsWith('[') || !parsed.hostname.endsWith(']')) return null
    return parsed.hostname.toLowerCase()
  } catch {
    return null
  }
}

/**
 * Parse a user-entered EasyTier peer and return its canonical transport URL.
 * Bare host:port input defaults to UDP. An empty value represents clearing the peer.
 */
export const normalizeEasyTierPeer = (input) => {
  if (typeof input !== 'string') return null
  const value = input.trim()
  if (!value) return ''
  if (value.length > MAX_PEER_LENGTH) return null

  const delimiter = value.indexOf('://')
  const scheme = delimiter < 0 ? 'udp' : value.slice(0, delimiter).toLowerCase()
  if (scheme !== 'udp' && scheme !== 'tcp') return null
  const authority = delimiter < 0 ? value : value.slice(delimiter + 3)
  if (!authority || /[\/@?#\\\s]/.test(authority)) return null

  let host
  let portText
  if (authority.startsWith('[')) {
    const closingBracket = authority.indexOf(']')
    if (closingBracket < 0 || authority[closingBracket + 1] !== ':' || authority.indexOf('[', 1) >= 0) return null
    host = validIpv6(authority.slice(0, closingBracket + 1))
    portText = authority.slice(closingBracket + 2)
  } else {
    const colon = authority.lastIndexOf(':')
    if (colon < 0 || authority.indexOf(':') !== colon) return null
    host = validHostname(authority.slice(0, colon))
    portText = authority.slice(colon + 1)
  }

  if (!host || !/^\d+$/.test(portText)) return null
  const port = Number(portText)
  if (!Number.isInteger(port) || port < 1 || port > 65535) return null
  const normalized = scheme + '://' + host + ':' + port
  return normalized.length <= MAX_PEER_LENGTH ? normalized : null
}

/** Keep the address shape recognizable in screenshots while hiding the host and port. */
export const maskEasyTierPeer = (input) => {
  const peer = normalizeEasyTierPeer(input)
  if (!peer) return '**'
  const delimiter = peer.indexOf('://')
  const scheme = peer.slice(0, delimiter + 3)
  const authority = peer.slice(delimiter + 3)
  const colon = authority.lastIndexOf(':')
  const host = authority.slice(0, colon)
  const port = authority.slice(colon + 1)
  let maskedHost
  if (host.startsWith('[')) {
    const groups = host.slice(1, -1).split(':')
    maskedHost = '[' + groups.slice(0, 2).join(':') + (groups.length > 2 ? ':' : '') + groups.slice(2).map(() => '****').join(':') + ']'
  } else if (/^\d+(?:\.\d+){3}$/.test(host)) {
    maskedHost = host.split('.').slice(0, 2).concat('**', '**').join('.')
  } else {
    maskedHost = host.split('.').map((label) => label.length > 1 ? label[0] + '***' : '*').join('.')
  }
  return scheme + maskedHost + ':' + '*'.repeat(port.length)
}

/** Parse a non-empty newline-separated peer list and reject invalid or duplicate addresses. */
export const parseEasyTierPeerList = (input) => {
  if (typeof input !== 'string') return null
  const entries = input.split(/\r?\n/).map((value) => value.trim()).filter(Boolean)
  if (!entries.length || entries.length > 128) return null
  const peers = entries.map(normalizeEasyTierPeer)
  if (peers.some((peer) => peer === null) || new Set(peers).size !== peers.length) return null
  return peers
}

/** Parse non-empty batch lines independently and flag duplicates against saved or earlier valid peers. */
export const parseEasyTierPeerCandidates = (input, existingPeers = []) => {
  if (typeof input !== 'string') return []
  const seen = new Set(existingPeers)
  return input.split(/\r?\n/).map((raw) => raw.trim()).filter(Boolean).map((raw) => {
    const peer = normalizeEasyTierPeer(raw)
    const duplicate = !!peer && seen.has(peer)
    if (peer) seen.add(peer)
    return { raw, peer: peer || '', duplicate }
  })
}
