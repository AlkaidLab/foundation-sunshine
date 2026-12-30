<script setup>
import { useI18n } from 'vue-i18n'
import { MButton, MIcon } from 'foundation-ui/vue'
import { pairingSource } from '../utils/pairing.js'

defineProps({ client: { type: Object, required: true }, disabled: Boolean })
defineEmits(['review'])
const { t } = useI18n()
</script>

<template>
  <article class="remote-review">
    <div class="remote-review__device" data-redact="client">
      <span class="remote-review__symbol"><MIcon name="verified_user" /></span>
      <div>
        <h3><bdi>{{ client.name || t('pin.unknown_client') }}</bdi></h3>
        <bdi>{{ pairingSource(client.remoteEnrollment.source, t) }}</bdi>
      </div>
    </div>
    <p>{{ t('connections.remote_review_hint') }}</p>
    <bdi class="remote-review__code" dir="ltr" data-redact="pin">{{ client.remoteEnrollment.code }}</bdi>
    <MButton variant="filled" icon="verified_user" :disabled="disabled" @click="$emit('review', client)">
      {{ t('connections.remote_review_action') }}
    </MButton>
  </article>
</template>

<style scoped>
.remote-review {
  box-sizing: border-box;
  width: 100%;
  display: grid;
  grid-template-columns: minmax(0, 1fr);
  container-type: inline-size;
  justify-items: center;
  gap: 16px;
  padding: clamp(16px, 4vw, 28px);
  border-radius: 24px;
  border: 1px solid var(--md-sys-color-outline-variant);
  background: var(--md-sys-color-surface-container-low);
  color: var(--md-sys-color-on-surface-variant);
  font: var(--m-body-medium);
  text-align: center;
  overflow-wrap: anywhere;
}
.remote-review__device { display: flex; align-items: center; gap: 12px; max-width: 100%; text-align: start; }
.remote-review__device > div { min-width: 0; }
.remote-review__symbol {
  display: grid; place-items: center; flex: none; width: 44px; height: 44px; border-radius: 50%; font-size: 24px;
  background: var(--md-sys-color-primary-container); color: var(--md-sys-color-on-primary-container);
}
.remote-review h3 { margin: 0 0 4px; color: var(--md-sys-color-on-surface); font: var(--m-title-large-emphasized); }
.remote-review p { margin: 0; max-width: 44ch; line-height: 1.55; }
.remote-review__code {
  padding: 8px 12px 8px 16px; border-radius: 12px;
  background: var(--md-sys-color-surface-container-highest); color: var(--md-sys-color-on-surface);
  font: 600 min(calc(26px * var(--m-text-scale, 1)), max(16px, 13cqi))/1.25 ui-monospace, monospace;
  letter-spacing: .14em;
}
.remote-review .m-btn { width: min(100%, 320px); height: auto; min-height: 48px; padding-block: 10px; font-weight: 600; white-space: normal; text-wrap: balance; }
@container (max-width: 18em) {
  .remote-review__device { flex-direction: column; text-align: center; gap: 6px; }
  .remote-review__code { padding-inline: 6px; letter-spacing: .08em; }
}
@media (max-height: 480px) {
  .remote-review { padding: 12px; gap: 10px; }
}
</style>
