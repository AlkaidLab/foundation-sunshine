import { computed, ref } from 'vue'

import { FORMATS, formatOf, hdrOf, modesFor } from 'foundation-ui/settings/index.js'

// The video format as one choice and "allow HDR" as one flag, over the two codec modes of the host (the pure part is foundation-ui settings/codecFormat.js).
export { FORMATS, formatOf, hdrOf, modesFor }

export function useCodecFormat(config) {
  const format = computed({
    get: () => formatOf(config),
    set: (value) => { Object.assign(config, modesFor(value, hdrOf(config))) },
  })
  const hdr = computed({
    get: () => hdrOf(config),
    set: (value) => { if (formatOf(config) !== 'h264') Object.assign(config, modesFor(formatOf(config), value)) },
  })
  return { format, hdr, hdrAvailable: computed(() => formatOf(config) !== 'h264') }
}

// A manual choice can disable a codec even when switching between two manual formats.
export function useCodecSelection(config) {
  const { format } = useCodecFormat(config)
  const pendingFormat = ref('')

  function selectFormat(value) {
    if (value === 'auto') {
      pendingFormat.value = ''
      if (format.value !== 'auto') {
        format.value = 'auto'
      }
    } else if (value !== format.value && FORMATS.includes(value)) {
      pendingFormat.value = value
    }
  }

  function confirmFormat() {
    if (pendingFormat.value) {
      format.value = pendingFormat.value
      pendingFormat.value = ''
    }
  }

  return { format, pendingFormat, selectFormat, confirmFormat }
}
