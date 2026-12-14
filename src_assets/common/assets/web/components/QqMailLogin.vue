<template>
  <form class="qq-mail-form" @submit.prevent="submit">
    <div class="qq-mail-fields">
      <label for="qq-email">{{ $t('welcome.mail_account_input') }}</label>
      <input id="qq-email" v-model.trim="email" class="qq-mail-input" type="text" inputmode="email" autocomplete="username" autocapitalize="none" :spellcheck="false" :placeholder="$t('welcome.mail_account_hint')" required :disabled="busy">
      <label for="qq-authorization">{{ $t('welcome.mail_authorization') }}</label>
      <input id="qq-authorization" v-model.trim="authorization" class="qq-mail-input" type="password" autocomplete="current-password" required :disabled="busy">
      <p v-if="message" role="status">{{ $t('welcome.' + message) }}</p>
      <button class="qq-mail-submit" type="submit" :disabled="busy">{{ $t('welcome.login') }}</button>
    </div>
  </form>
</template>

<script setup>
import { ref } from 'vue'
import { apiPostJson } from '../utils/apiFetch.js'
const emit = defineEmits(['done'])
const email = ref('')
const authorization = ref('')
const busy = ref(false)
const message = ref('')
async function submit() {
  if (busy.value) return
  const account = email.value.trim()
  const numeric = /^[0-9]+$/.test(account)
  if (numeric ? account.length < 6 || account.length > 64 : !/^[a-z0-9._+\-]{1,64}@qq\.com$/i.test(account)) {
    message.value = 'mail_account_hint'
    return
  }
  const address = numeric ? account + '@qq.com' : account.replace(/@qq\.com$/i, '@qq.com')
  busy.value = true
  message.value = ''
  try {
    const result = await apiPostJson('/api/qq-mail/connect', { email: address, authorization: authorization.value })
    if (result.status !== true) throw new Error('mail_login_failed')
    authorization.value = ''
    emit('done')
  } catch (err) {
    if (err.status === 409) {
      emit('done')
      return
    }
    message.value = ['mail_wait', 'mail_local_only'].includes(err.message) ? err.message : 'mail_login_failed'
  } finally {
    busy.value = false
  }
}
</script>

<style scoped>
.qq-mail-form { width: min(440px, 100%); margin: 12vh auto 0; padding: 24px; border-radius: 24px; background: var(--md-sys-color-surface-container); color: var(--md-sys-color-on-surface); }
.qq-mail-fields { display: grid; gap: 12px; }
.qq-mail-input { width: 100%; padding: 12px; border: 1px solid var(--md-sys-color-outline); border-radius: 8px; background: var(--md-sys-color-surface); color: inherit; }
.qq-mail-submit, .qq-mail-restart { padding: 10px 16px; border: 0; border-radius: 24px; font: inherit; cursor: pointer; }
.qq-mail-submit { background: var(--md-sys-color-primary); color: var(--md-sys-color-on-primary); }
.qq-mail-restart { background: transparent; color: var(--md-sys-color-primary); }
.qq-mail-submit:disabled, .qq-mail-restart:disabled { opacity: .6; cursor: wait; }
</style>
