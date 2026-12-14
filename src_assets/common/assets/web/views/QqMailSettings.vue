<template>
  <MPage :title="t('welcome.qq_mode')">
    <p v-if="!onHost" role="status">{{ t('welcome.mail_local_only') }}</p>
    <p v-else-if="state === 'loading'" role="status">{{ t('apps.loading') }}</p>
    <div v-else-if="state === 'error'" role="status">
      {{ t('_common.error') }}
      <button type="button" @click="loadStatus">{{ t('ds5.retry') }}</button>
    </div>
    <section v-else-if="state === 'connected'" class="mail-card" :aria-label="t('welcome.mail_address')">
      <div class="mail-identity">
        <span class="mail-icon" aria-hidden="true"><MIcon name="inbox" /></span>
        <div class="mail-details">
          <span class="mail-label">{{ t('welcome.mail_signed_in') }}</span>
          <strong>{{ email }}</strong>
        </div>
      </div>
      <MButton variant="outlined" icon="logout" :disabled="busy" @click="disconnect">
        {{ t('welcome.mail_sign_out') }}
      </MButton>
      <p v-if="logoutError" class="mail-error" role="alert">{{ t('welcome.mail_sign_out_error') }}</p>
    </section>
    <QqMailLogin v-else class="settings-mail-form" @done="loadStatus" />
    <section v-if="state === 'connected'" class="mail-devices" aria-labelledby="mail-devices-title">
      <div class="mail-devices-header">
        <h2 id="mail-devices-title">{{ t('welcome.mail_devices') }}</h2>
        <MButton variant="text" icon="refresh" :disabled="deviceLoading || deviceBusy" @click="loadDevices">
          {{ t('welcome.mail_devices_refresh') }}
        </MButton>
      </div>
      <p v-if="deviceLoading" role="status">{{ t('apps.loading') }}</p>
      <p v-else-if="deviceLoadError" role="alert">{{ t('welcome.mail_devices_error') }}</p>
      <p v-else-if="!devices.length" role="status">{{ t('welcome.mail_devices_empty') }}</p>
      <ul v-else class="mail-device-list">
        <li v-for="device in devices" :key="device.uuid" class="mail-card mail-device">
          <div class="mail-identity">
            <span class="mail-icon" aria-hidden="true"><MIcon name="devices" /></span>
            <div class="mail-details">
              <strong>{{ device.name || t('welcome.mail_devices_unnamed') }}</strong>
              <span class="mail-label">{{ connectionLabel(device) }}</span>
            </div>
          </div>
          <MButton variant="text" icon="link_off" :disabled="deviceBusy || !device.streaming" @click="disconnectError = false; selectedDevice = device">
            {{ t('welcome.mail_devices_disconnect') }}
          </MButton>
        </li>
      </ul>
    </section>
    <ConfirmDialog
      dialog-id="qq-mail-disconnect-device" :show="!!selectedDevice"
      :title="t('welcome.mail_devices_disconnect_title', { name: selectedDevice?.name || t('welcome.mail_devices_unnamed') })"
      title-icon="warning"
      tone="danger"
      :dismissible="!deviceBusy"
      :close-label="t('_common.close')"
      @close="selectedDevice = null"
    >
      <p>{{ t('welcome.mail_devices_disconnect_body') }}</p>
      <p v-if="disconnectError" role="alert">{{ t('welcome.mail_devices_disconnect_error') }}</p>
      <template #actions>
        <MButton variant="text" :disabled="deviceBusy" @click="selectedDevice = null">{{ t('_common.cancel') }}</MButton>
        <MButton variant="danger" :disabled="deviceBusy" @click="disconnectDevice">{{ t('welcome.mail_devices_disconnect') }}</MButton>
      </template>
    </ConfirmDialog>
  </MPage>
</template>

<script setup>
import { onMounted, ref } from 'vue'
import { useI18n } from 'vue-i18n'
import { MPage, MButton, MIcon } from 'foundation-ui/vue'
import QqMailLogin from '../components/QqMailLogin.vue'
import ConfirmDialog from '../components/common/ConfirmDialog.vue'

import { apiJson, apiPostJson } from '../utils/apiFetch.js'

const { t, locale } = useI18n()
const state = ref('loading')
const email = ref('')
const busy = ref(false)
const logoutError = ref(false)
const devices = ref([])
const deviceLoading = ref(false)
const deviceLoadError = ref(false)
const deviceBusy = ref(false)
const selectedDevice = ref(null)
const disconnectError = ref(false)

function connectionLabel(device) {
  if (device.streaming) return t('welcome.mail_devices_streaming')
  if (!device.lastSessionEnded) return t('welcome.mail_devices_no_session')
  const time = new Intl.DateTimeFormat(locale.value.replace('_', '-'), {
    dateStyle: 'medium',
    timeStyle: 'short',
  }).format(device.lastSessionEnded)
  return t('welcome.mail_devices_last', { time })
}

async function loadDevices() {
  deviceLoading.value = true
  deviceLoadError.value = false
  try {
    const result = await apiJson('/api/clients/list', { cache: 'no-store' })
    if (!Array.isArray(result.named_certs)) throw new Error('Invalid client list')
    devices.value = result.named_certs.filter(device => device.pairedByMailbox === true)
  } catch {
    deviceLoadError.value = true
  } finally {
    deviceLoading.value = false
  }
}

async function disconnectDevice() {
  if (!selectedDevice.value?.streaming || deviceBusy.value) return
  deviceBusy.value = true
  disconnectError.value = false
  try {
    const result = await apiPostJson('/api/clients/disconnect', { uuid: selectedDevice.value.uuid })
    if (result.status !== true) throw new Error('Disconnect failed')
    selectedDevice.value = null
    await loadDevices()
  } catch {
    disconnectError.value = true
  } finally {
    deviceBusy.value = false
  }
}
const onHost = ['127.0.0.1', 'localhost', '[::1]'].includes(window.location.hostname)
async function loadStatus() {
  if (!onHost) return
  state.value = 'loading'
  try {
    const result = await apiJson('/api/qq-mail/status', { cache: 'no-store' })
    if (typeof result.connected !== 'boolean') throw new Error('Invalid mailbox status')
    email.value = result.email
    state.value = result.connected ? 'connected' : 'empty'
    if (result.connected) await loadDevices()
  } catch {
    state.value = 'error'
  }
}
async function disconnect() {
  if (busy.value) return
  busy.value = true
  logoutError.value = false
  try {
    await apiPostJson('/api/qq-mail/disconnect', { email: email.value })
    await loadStatus()
  } catch (error) {
    if (error.status === 409) await loadStatus()
    else logoutError.value = true
  } finally {
    busy.value = false
  }
}
onMounted(loadStatus)
</script>

<style scoped>
.mail-card {
  box-sizing: border-box;
  display: flex;
  flex-wrap: wrap;
  align-items: center;
  gap: 18px 24px;
  max-width: 640px;
  padding: clamp(18px, 4vw, 28px);
  border-radius: 24px;
  background: var(--md-sys-color-surface-container);
}
.mail-identity { display: flex; flex: 1 1 240px; min-width: 0; align-items: center; gap: 14px; }
.mail-icon { flex: none; display: grid; place-items: center; width: 48px; height: 48px; border-radius: 16px; background: var(--md-sys-color-secondary-container); color: var(--md-sys-color-on-secondary-container); }
.mail-details { display: grid; min-width: 0; gap: 5px; }
.mail-label { font-size: .875rem; color: var(--md-sys-color-on-surface-variant); }
.mail-details strong { font-size: 1.125rem; font-weight: 600; overflow-wrap: anywhere; }
.mail-error { flex-basis: 100%; margin: 0; color: var(--md-sys-color-error); }
.mail-devices { max-width: 640px; margin-top: 28px; }
.mail-devices-header { display: flex; flex-wrap: wrap; justify-content: space-between; align-items: center; gap: 8px; }
.mail-devices-header h2 { margin: 0; font-size: 1.125rem; font-weight: 600; }
.mail-device-list { list-style: none; display: grid; gap: 8px; margin: 12px 0 0; padding: 0; }
.mail-device { padding: 16px; }
.settings-mail-form { box-sizing: border-box; margin: 0; }
.settings-mail-form :deep(input) { box-sizing: border-box; }
</style>
