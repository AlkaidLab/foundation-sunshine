import test from 'node:test'
import assert from 'node:assert/strict'
import { FOUNDATION_REPOSITORY_URL, openFoundationRepository, requestFoundationStar } from '../utils/githubStarSupport.js'

const url = 'https://github.com/AlkaidLab/foundation-sunshine'
const local = new URL('http://127.0.0.1:48090/')
function panel(check, open = () => true) {
  const calls = []
  const invoke = async (...args) => {
    calls.push(args)
    return args[0] === 'check_foundation_star' ? check() : open()
  }
  return { calls, location: local, __TAURI__: { core: { invoke } } }
}

test('Web opens the fixed URL in the click turn without accessing a local bridge', async () => {
  const calls = []
  const win = {
    location: new URL('https://example.org/'),
    __FOUNDATION_DESKTOP_GITHUB__: { check: () => assert.fail('legacy bridge') },
    open: (...args) => { calls.push(args); return null },
  }
  const pending = requestFoundationStar(win)
  assert.deepEqual(calls, [[url, '_blank', 'noopener,noreferrer']])
  assert.equal(await pending, 'requested')
  assert.equal(FOUNDATION_REPOSITORY_URL, url)
})

test('a non-panel origin cannot request local verification', async () => {
  const win = panel(() => true)
  win.location = new URL('https://example.org/')
  win.open = () => null
  assert.equal(await requestFoundationStar(win), 'requested')
  assert.deepEqual(win.calls, [])
})

test('the CLI status is read afresh on each click and never authorizes a write', async () => {
  const statuses = [true, false]
  const win = panel(() => statuses.shift())
  assert.equal(await requestFoundationStar(win), 'starred')
  assert.deepEqual(win.calls, [['check_foundation_star']])
  assert.equal(await requestFoundationStar(win), 'requested')
  assert.deepEqual(win.calls.slice(1), [['check_foundation_star'], ['open_external_url', { url }]])
})

test('old panel, permission errors, malformed values and timeout preserve the link', async () => {
  for (const check of [
    () => { throw Error('not allowed') }, () => null, () => undefined,
    () => 'true', () => ({ starred: true, url: 'https://example.org/' }),
    () => new Promise(() => {}),
  ]) {
    const win = panel(check)
    assert.equal(await requestFoundationStar(win, 10), 'requested')
    assert.deepEqual(win.calls, [['check_foundation_star'], ['open_external_url', { url }]])
  }
})

test('rejected or refused external opens are errors and never retried automatically', async () => {
  for (const open of [() => false, () => { throw Error('refused') }]) {
    const win = panel(() => false, open)
    assert.equal(await requestFoundationStar(win), 'error')
    assert.equal(win.calls.length, 2)
  }
})

test('open anyway after a CLI match opens only the fixed repository without another check', async () => {
  const win = panel(() => true)
  assert.equal(await requestFoundationStar(win), 'starred')
  assert.equal(await openFoundationRepository(win), 'requested')
  assert.deepEqual(win.calls, [['check_foundation_star'], ['open_external_url', { url }]])
})

test('open anyway respects native refusal and never falls back to a browser popup', async () => {
  const win = panel(() => true, () => false)
  let popups = 0
  win.open = () => { popups++ }
  assert.equal(await openFoundationRepository(win), 'error')
  assert.deepEqual(win.calls, [['open_external_url', { url }]])
  assert.equal(popups, 0)
})
