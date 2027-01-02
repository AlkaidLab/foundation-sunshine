import { realpathSync } from 'node:fs'
import { resolve } from 'node:path'

// The pinned foundation-ui freezes its metadata at module initialization. Apply
// these two upstream changes in memory, without editing the shared checkout.
export function patchFoundationModule(path, source) {
  if (path === 'settings/meta.js' && !source.includes('usb_mic_default_input:')) {
    const anchor = 'stream_mic: S(1, true),'
    if (!source.includes(anchor)) throw new Error('Review foundation-ui microphone metadata after updating the pin')
    return source.replace(anchor, anchor + '\n  usb_mic_default_input: S(2, false),')
  }
  if (path === 'search/index.js') {
    // A complete action phrase including a filler word outranks settings
    // which only match its non-filler words. Keep single-word scoring intact.
    const anchor = 'return { tier, ranges: mergeRanges(ranges) }'
    if (!source.includes(anchor)) throw new Error('Review foundation-ui action phrase scoring after updating the pin')
    return source.replace(anchor, `if (row.doc.type === 'action' && ws.length > 1 && ws.some(q => q.stop) &&
      row.t.endsWith(' ' + ws.map(q => q.w).join(' '))) tier = Math.min(tier, 0.5)
  ${anchor}`)
  }
  return source
}

export function foundationSettings(dir) {
  const root = realpathSync(resolve(dir, 'src')).replaceAll('\\', '/') + '/'
  return {
    name: 'sunshine-foundation-settings',
    enforce: 'pre',
    transform(source, id) {
      if (!id.startsWith(root)) return
      const updated = patchFoundationModule(id.slice(root.length), source)
      if (updated !== source) return updated
    },
  }
}
