import { computed, ref, toValue } from 'vue'

import { FORMATS, formatOf, hdrOf, modesFor } from 'foundation-ui/settings/index.js'

// The video format as one choice and "allow HDR" as one flag, over the two codec modes of the host (the pure part is foundation-ui settings/codecFormat.js).
export { FORMATS, formatOf, hdrOf, modesFor }

export function useCodecFormat(source) {
  const format = computed({
    get: () => formatOf(toValue(source)),
    set: (value) => {
      const config = toValue(source)
      Object.assign(config, modesFor(value, hdrOf(config)))
    },
  })
  const hdrAvailable = computed(() => format.value !== 'h264')
  const hdr = computed({
    get: () => hdrOf(toValue(source)),
    set: (value) => {
      if (hdrAvailable.value) {
        Object.assign(toValue(source), modesFor(format.value, value))
      }
    },
  })
  return { format, hdr, hdrAvailable }
}

// A manual choice can disable a codec even when switching between two manual formats.
export function useCodecSelection(source) {
  const { format } = useCodecFormat(source)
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
