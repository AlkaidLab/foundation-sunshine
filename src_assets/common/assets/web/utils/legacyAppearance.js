const appearanceKey = 'foundation-ui.appearance'
const imageKey = 'foundation-ui.appearance.image'

export function migrateLegacyAppearance(storage) {
  const raw = storage.getItem(appearanceKey)
  const previous = raw === null ? null : JSON.parse(raw)
  // Older versions could finish the mode migration before copying the image.
  if (raw !== null && !(previous && Object.keys(previous).length === 1 && ['light', 'dark'].includes(previous.mode))) return

  const mode = previous?.mode ?? storage.getItem('theme')
  const explicitMode = mode === 'light' || mode === 'dark'
  const legacy = storage.getItem('customBackground')
  const image = storage.getItem(imageKey)
  if (legacy && /^(data:image|https?:)/.test(legacy) && (!image || image === legacy)) {
    if (!image) storage.setItem(imageKey, legacy)
    storage.setItem(appearanceKey, JSON.stringify({ background: 'wallpaper', source: 'file', mode: explicitMode ? mode : 'system' }))
  } else if (raw === null && explicitMode) {
    storage.setItem(appearanceKey, JSON.stringify({ mode }))
  }
}
