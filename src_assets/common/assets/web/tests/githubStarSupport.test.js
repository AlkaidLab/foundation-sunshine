import test from 'node:test'
import assert from 'node:assert/strict'
import { FOUNDATION_REPOSITORY, checkFoundationStar, requestFoundationStar } from '../utils/githubStarSupport.js'

const desktop = (check) => ({ __TAURI_INTERNALS__: {}, __FOUNDATION_DESKTOP_GITHUB__: { check } })

test('remote Web has no access to a local gh bridge', async () => {
  let called = false
  const result = await checkFoundationStar({ root: { __FOUNDATION_DESKTOP_GITHUB__: { check: () => { called = true } } } })
  assert.deepEqual(result, { kind: 'web' })
  assert.equal(called, false)
})

test('a public already-starred repository is read-only', async () => {
  const result = await requestFoundationStar({
    root: desktop(async ({ repository }) => ({ repository, account: 'sunny', public: true, starred: true })),
    open: () => assert.fail('already-starred account must not open a write flow'),
  })
  assert.equal(result.kind, 'starred')
  assert.equal(result.account, 'sunny')
})

test('an explicit click rechecks the fixed repository and opens only GitHub', async () => {
  const opened = []
  const result = await requestFoundationStar({
    root: desktop(async ({ repository }) => ({ repository, account: 'sunny', public: true, starred: false })),
    open: (url) => opened.push(url),
  })
  assert.equal(result.kind, 'opened')
  assert.deepEqual(opened, [`https://github.com/${FOUNDATION_REPOSITORY}`])
})

test('account changes and failures never open a non-GitHub destination', async () => {
  const opened = []
  const result = await requestFoundationStar({
    root: desktop(async () => ({ repository: 'AlkaidLab/other-repository', account: 'other', public: true, starred: false })),
    open: (url) => opened.push(url),
  })
  assert.equal(result.kind, 'error')
  assert.deepEqual(opened, [])
})

test('a slow bridge is treated as a failure', async () => {
  const result = await checkFoundationStar({
    root: desktop(() => new Promise(() => {})),
    timeoutMs: 5,
  })
  assert.deepEqual(result, { kind: 'error', reason: 'invalid-or-timeout' })
})
