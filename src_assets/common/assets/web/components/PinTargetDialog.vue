<script setup>
import { computed, onBeforeUnmount, ref } from 'vue'
import { MButton, MDialog, captionTexts, connectTexts } from 'foundation-ui/vue'
import { apiJson } from '../utils/apiFetch.js'
import { pairingSource } from '../utils/pairing.js'
import { messageCatalog } from '../platform-i18n.js'

// The dashboard, connection dialog and onboarding forms only emit a PIN.
// Show a fixed list for explicit confirmation. A later poll must never retarget it.
const props = defineProps({ locale: { type: String, required: true } })
const text = computed(() => connectTexts(props.locale))
const catalog = messageCatalog()
const choices = ref([])
const open = ref(false)
let finish
let controller
function settle(id = '') {
  controller?.abort()
  controller = null
  open.value = false
  choices.value = []
  finish?.(id)
  finish = null
}
async function choose() {
  if (controller || finish) return ''
  controller = new AbortController()
  const { signal } = controller
  const timeout = setTimeout(() => controller?.abort(), 10000)
  try {
    const { requests } = await apiJson('/api/pairing/pending', { signal })
    if (signal.aborted || !Array.isArray(requests)) return ''
    choices.value = requests.filter(row => row?.id)
    open.value = true
    return new Promise(resolve => { finish = resolve })
  } finally {
    clearTimeout(timeout)
    controller = null
  }
}
onBeforeUnmount(() => settle())
defineExpose({ choose })
</script>

<template>
  <MDialog :model-value="open" :title="text.pairGo" icon="dialpad" tone="info" @update:model-value="value => { if (!value) settle() }">
    <p v-if="!choices.length" class="m-dialog__message">{{ text.pinFailed }}</p>
    <div v-else class="pin-targets" data-redact="client">
      <MButton v-for="row in choices" :key="row.id" variant="tonal" @click="settle(row.id)">
        <span>
          {{ text.pendingTitle.replace('{name}', () => row.device_name) }} · {{ row.id.slice(0, 6) }}
          <bdi v-if="catalog">{{ pairingSource(row.source, catalog.t) }}</bdi>
        </span>
      </MButton>
    </div>
    <template #actions>
      <MButton autofocus variant="text" @click="settle()">{{ captionTexts(locale).back }}</MButton>
    </template>
  </MDialog>
</template>

<style scoped>
.pin-targets { display: grid; gap: 8px; overflow-wrap: anywhere; }
.pin-targets bdi { display: block; }
</style>
