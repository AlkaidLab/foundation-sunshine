import test from 'node:test'
import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { startHarness } from './helpers/editorHarness.js'
import { click, findAll, isDisabled, textOf } from './helpers/fakeDom.js'

test('the panel can undo the exact approval after the list refreshes, including after a failed undo', async () => {
  const messages = JSON.parse(readFileSync(new URL('../public/assets/locale/zh.json', import.meta.url), 'utf8'))
  const requestId = '1234abcd'.repeat(8)
  const originalFetch = globalThis.fetch
  const originalLocation = globalThis.location
  globalThis.location = new URL('https://localhost/pin?remoteApproval=' + requestId)
  const harness = await startHarness()
  let page
  const actions = []
  globalThis.fetch = async (url, options) => {
    const answer = data => new Response(JSON.stringify(data))
    if (url === '/api/clients/list') {
      const current = actions.length ? 'b'.repeat(64) : requestId
      return answer({
        status: true, remoteConnect: { enabled: true, canApproveEnrollment: true },
        named_certs: [{
          uuid: 'phone', name: 'Phone', remoteEnrollment: {
            requestId: current, code: current.slice(0, 8), source: { kind: 'lan', ip: '192.168.1.3' },
          },
        }],
      })
    }
    if (options?.method === 'POST') {
      actions.push([url, JSON.parse(options.body)])
      return answer({ status: actions.length !== 2 })
    }
    return answer({})
  }
  try {
    const { default: Pin } = await harness.load('/views/Pin.vue')
    page = await harness.mount(Pin, {}, {}, { messages })
    const dialog = () => findAll(page.root, el => el.tagName === 'dialog' && el.open)[0]
    const buttons = () => findAll(dialog(), el => el.tagName === 'button')
    const [allow, cancel] = buttons()
    assert.match(textOf(allow), /允许远程连接/)
    assert.match(allow.className, /m-btn--outlined/)
    assert.equal(textOf(cancel), '取消')
    assert.ok(cancel.hasAttribute('autofocus') || cancel.autofocus)
    click(allow)
    await page.settle(1)
    const [undo, close] = buttons()
    assert.match(textOf(dialog()), /Phone/)
    assert.match(textOf(dialog()), /192.168.1.3/)
    assert.match(textOf(dialog()), /1234abcd/)
    assert.match(textOf(undo), /撤销授权/)
    assert.equal(textOf(close), '关闭')
    assert.ok(isDisabled(undo))
    click(undo)
    assert.equal(actions.length, 1)
    await page.settle(35)
    await page.press(undo)
    assert.match(textOf(dialog()), /未能确认撤销结果/)
    await page.press(undo)
    assert.equal(dialog(), undefined)
    const body = { uuid: 'phone', request_id: requestId }
    assert.deepEqual(actions, [
      ['/api/clients/approve-remote-enrollment', body],
      ['/api/clients/undo-remote-enrollment', body],
      ['/api/clients/undo-remote-enrollment', body],
    ])
  } finally {
    page?.unmount()
    await harness.close()
    globalThis.fetch = originalFetch
    globalThis.location = originalLocation
  }
})

test('lost approval reply opens undo, and revisiting Clients recovers both operations without a QR or a second approval', async t => {
  const messages = JSON.parse(readFileSync(new URL('../public/assets/locale/zh.json', import.meta.url), 'utf8'))
  const requestId = 'ca11ab1e'.repeat(8)
  const invitation = 'd'.repeat(64)
  const originalLocation = globalThis.location
  globalThis.location = new URL('https://localhost/pin?remoteApproval=' + requestId)
  const harness = await startHarness()
  let page
  t.after(async () => {
    page?.unmount()
    await harness.close()
    globalThis.location = originalLocation
  })
  let approved = false, active = invitation
  const posts = []
  t.mock.method(globalThis, 'fetch', async (url, options) => {
    const answer = data => new Response(JSON.stringify(data))
    if (url === '/api/clients/list') {
      const details = { requestId, code: requestId.slice(0, 8), source: { kind: 'lan', ip: '192.168.1.4' } }
      return answer({
        status: true, remoteConnect: { enabled: true, running: true, canApproveEnrollment: true, activeInviteId: active },
        named_certs: [{ uuid: 'tablet', name: 'Tablet', [approved ? 'recentRemoteApproval' : 'remoteEnrollment']: details }],
      })
    }
    if (options?.method === 'POST') {
      posts.push([url, JSON.parse(options.body)])
      if (url.endsWith('/approve-remote-enrollment')) {
        approved = true
        throw new Error('reply lost')
      }
      if (url.endsWith('/invite/cancel')) active = ''
      return answer({ status: true })
    }
    return answer({})
  })
  const { default: Pin } = await harness.load('/views/Pin.vue')
  const dialog = () => findAll(page.root, el => el.tagName === 'dialog' && el.open)[0]
  page = await harness.mount(Pin, {}, {}, { messages })
  await page.press(page.button('允许远程连接'))
  assert.match(textOf(dialog()), /撤销授权/)
  assert.match(textOf(dialog()), /ca11ab1e/)
  page.unmount()
  globalThis.location = new URL('https://localhost/pin')
  page = await harness.mount(Pin, {}, {}, { messages })
  assert.equal(dialog(), undefined)
  assert.match(page.text(), /已允许 Tablet 远程连接/)
  await page.press(page.button('取消邀请'))
  assert.equal(page.buttons('取消邀请').length, 0)
  await page.press(page.button('撤销授权'))
  assert.match(textOf(dialog()), /192.168.1.4/)
  assert.deepEqual(posts, [
    ['/api/clients/approve-remote-enrollment', { uuid: 'tablet', request_id: requestId }],
    ['/api/remote-connect/invite/cancel', { id: invitation }],
  ])
})

test('leaving the pairing page while it loads does not start a background poll', async t => {
  const originalLocation = globalThis.location
  globalThis.location = new URL('https://localhost/pin#pairing-remote')
  const harness = await startHarness()
  t.after(async () => {
    await harness.close()
    globalThis.location = originalLocation
  })
  let finish
  t.mock.method(globalThis, 'fetch', async url => {
    if (url === '/api/color-profiles') return new Promise(resolve => { finish = resolve })
    if (url === '/api/clients/list') return Response.json({
      status: true, named_certs: [], remoteConnect: { enabled: true, running: true, canApproveEnrollment: true },
    })
    return Response.json({})
  })
  const { default: Pin } = await harness.load('/views/Pin.vue')
  const page = await harness.mount(Pin, {})
  page.unmount()
  assert.ok(finish)
  const intervals = t.mock.method(globalThis, 'setInterval', () => 0)
  finish(Response.json({ status: true, profiles: [] }))
  await page.settle(2)
  assert.equal(intervals.mock.callCount(), 0)
})
