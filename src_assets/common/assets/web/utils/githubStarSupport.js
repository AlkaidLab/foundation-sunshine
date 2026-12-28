import { openExternalUrl } from './helpers.js'

export const FOUNDATION_REPOSITORY_URL = 'https://github.com/AlkaidLab/foundation-sunshine'

// Only the panel's loopback frame can ask. The panel ACL enforces the exact
// bound port and window. No account, command arguments or URLs cross this API.
async function checkedStar(invoke, timeoutMs) {
  let timer
  try {
    const status = await Promise.race([
      invoke('check_foundation_star'),
      new Promise((resolve) => { timer = setTimeout(() => resolve(null), timeoutMs) }),
    ])
    return typeof status === 'boolean' ? status : null
  } catch {
    // Older panels, missing gh and permission failures leave the link usable.
    return null
  } finally {
    clearTimeout(timer)
  }
}

function panelInvoke(win) {
  if (win?.location?.protocol !== 'http:' || win.location.hostname !== '127.0.0.1' || !win.location.port) return null
  const invoke = win.__TAURI__?.core?.invoke
  return typeof invoke === 'function' ? invoke : null
}

export async function requestFoundationStar(win = globalThis.window, timeoutMs = 4000) {
  const invoke = panelInvoke(win)
  if (invoke && await checkedStar(invoke, timeoutMs) === true) return 'starred'
  return openFoundationRepository(win)
}

// An explicit "open anyway" must not ask the CLI again or bypass an IPC refusal.
export async function openFoundationRepository(win = globalThis.window) {
  try {
    // Keep the browser call synchronous with the click. With noopener even a
    // successful window.open can return null, so only report explicit errors.
    if (panelInvoke(win)) await openExternalUrl(FOUNDATION_REPOSITORY_URL, win)
    else win.open(FOUNDATION_REPOSITORY_URL, '_blank', 'noopener,noreferrer')
    return 'requested'
  } catch {
    return 'error'
  }
}
