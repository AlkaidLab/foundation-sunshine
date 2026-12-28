export const FOUNDATION_REPOSITORY = 'AlkaidLab/foundation-sunshine'
export const FOUNDATION_REPOSITORY_URL = `https://github.com/${FOUNDATION_REPOSITORY}`

const isTrustedDesktop = (environment) => Boolean(
  environment?.tauriInternals && environment?.bridge
  && typeof environment.bridge.check === 'function',
)

const sameRepository = (value) => value === FOUNDATION_REPOSITORY

const normalize = (value) => {
  if (!value || !sameRepository(value.repository) || typeof value.account !== 'string') return null
  return {
    account: value.account,
    repository: value.repository,
    public: value.public === true,
    starred: value.starred === true,
    reason: typeof value.reason === 'string' ? value.reason : '',
  }
}

const withTimeout = (promise, timeoutMs) => Promise.race([
  promise,
  new Promise((resolve) => setTimeout(() => resolve(null), timeoutMs)),
])

export const desktopEnvironment = (root = globalThis) => ({
  tauriInternals: root?.__TAURI_INTERNALS__,
  bridge: root?.__FOUNDATION_DESKTOP_GITHUB__,
})

// The native panel may provide this bridge. It is deliberately absent from the Web UI.
// The bridge owns the `gh` invocation and must return only public repository/account data.
export async function checkFoundationStar({ root = globalThis, timeoutMs = 4000 } = {}) {
  const environment = desktopEnvironment(root)
  if (!isTrustedDesktop(environment)) return { kind: 'web' }
  try {
    const result = normalize(await withTimeout(
      Promise.resolve(environment.bridge.check({ repository: FOUNDATION_REPOSITORY })),
      timeoutMs,
    ))
    if (!result) return { kind: 'error', reason: 'invalid-or-timeout' }
    if (!result.public) return { kind: 'error', reason: result.reason || 'private-repository' }
    return result.starred ? { kind: 'starred', ...result } : { kind: 'ready', ...result }
  } catch (error) {
    return { kind: 'error', reason: error?.code || error?.message || 'check-failed' }
  }
}

// A fresh check is made for every explicit click. This prevents a stale account result
// from authorizing a different account after GitHub has been switched in the browser.
export async function requestFoundationStar({ root = globalThis, open = () => {}, timeoutMs = 4000 } = {}) {
  const status = await checkFoundationStar({ root, timeoutMs })
  if (status.kind === 'starred') return status
  if (status.kind === 'ready' || status.kind === 'web') {
    open(FOUNDATION_REPOSITORY_URL)
    return status.kind === 'ready' ? { ...status, kind: 'opened' } : status
  }
  return status
}
