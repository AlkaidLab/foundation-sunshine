// The final row contains delete, 0 and an empty cell. A disabled delete
// is skipped. At the outer edges the caller moves to the form controls.
export function nextPinKey(index, key, hasDigits) {
  const step = { ArrowLeft: -1, ArrowRight: 1, ArrowUp: -3, ArrowDown: 3 }[key]
  if (!step) return index
  const next = index + step
  if (Math.abs(step) === 1 && Math.floor(next / 3) !== Math.floor(index / 3)) return index
  if (next === 11 || (next === 9 && !hasDigits)) return key === 'ArrowDown' ? 10 : index
  return next
}

export function navigatePin(event) {
  if (!event.key.startsWith('Arrow') || event.altKey || event.metaKey || event.ctrlKey) return
  const root = event.currentTarget
  const target = event.target
  const keys = [...root.querySelectorAll('.m-pin__key')]
  const index = keys.indexOf(target)
  let next
  if (index >= 0) {
    const pos = nextPinKey(index, event.key, !keys[9].disabled)
    if (pos === index) return
    next = keys[pos] || (pos < 0 ? root.querySelector('.pin-pair__name .m-field')
      : root.closest('dialog')?.querySelector('.pin-pill:not(:disabled)'))
  } else if (event.key === 'ArrowUp' || event.key === 'ArrowDown') {
    // Keep horizontal keys for radio selection and text editing.
    const stops = [...root.querySelectorAll('button:not(:disabled):not([tabindex="-1"]), .m-field')]
      .filter(el => el.getClientRects().length && (!el.classList.contains('m-pin__key') || el === keys[0]))
    const at = stops.findIndex(el => el === target || el.contains(target))
    if (at < 0) return
    next = stops[at + (event.key === 'ArrowUp' ? -1 : 1)]
    if (target.closest('.m-seg')) event.stopPropagation()
  }
  if (next) {
    event.preventDefault()
    const input = next.classList.contains('m-field') && next.querySelector('.m-input')
    if (input) input.focus()
    else next.focus()
  }
}

// Read one action per press. A held confirmation must never carry over to
// a newly opened prompt. Prefer the hat to simultaneous stick movement.
export function pairingPadAction(pad, previous) {
  const down = index => pad.buttons[index]?.pressed
  if (down(1)) return 'cancel'
  if (down(0)) return 'press'
  if (down(12)) return 'ArrowUp'
  if (down(13)) return 'ArrowDown'
  if (down(14)) return 'ArrowLeft'
  if (down(15)) return 'ArrowRight'
  const [x = 0, y = 0] = pad.axes
  const magnitude = Math.max(Math.abs(x), Math.abs(y))
  if (magnitude < 0.35) return null
  if (magnitude < 0.6) return previous?.startsWith('Arrow') ? previous : null
  if (Math.abs(x) > Math.abs(y)) return x < 0 ? 'ArrowLeft' : 'ArrowRight'
  return y < 0 ? 'ArrowUp' : 'ArrowDown'
}

export function watchPairingPad(form, cancel) {
  let previous
  let device
  const timer = setInterval(() => {
    const root = form()
    const sheet = root?.closest('dialog[open]')
    if (!sheet || !document.hasFocus() || document.hidden) { device = undefined; return }
    let pad
    try { pad = Array.from(navigator.getGamepads?.() || []).find(p => p?.connected && p.mapping === 'standard') }
    catch { clearInterval(timer); return }
    if (!pad) { device = undefined; return }
    const action = pairingPadAction(pad, previous)
    const held = device !== pad.index || previous === action
    previous = action
    device = pad.index
    if (!action || held) return
    const target = document.activeElement
    if (target.closest('dialog') !== sheet) return
    if (action === 'cancel') { cancel(); return }
    if (action === 'press') { target.click(); return }
    target.dispatchEvent(new KeyboardEvent('keydown', { key: action, bubbles: true, cancelable: true }))
  }, 33)
  return () => clearInterval(timer)
}
