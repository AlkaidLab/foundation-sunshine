<script setup>
import { MBanner, MButton } from 'foundation-ui/vue'

const props = defineProps({ pin: { type: Object, required: true } })
defineEmits(['resume'])
const { activeInviteId, cancellingInvite, inviteCancelFailed, cancelRemoteInvite } = props.pin
</script>

<template>
  <MBanner v-if="activeInviteId" :key="activeInviteId" class="invite-notice" :tone="inviteCancelFailed ? 'error' : 'info'" :icon="inviteCancelFailed ? 'warning' : 'hub'">
    {{ $t(inviteCancelFailed ? 'connections.remote_invite_cancel_failed' : 'connections.remote_invite_active') }}
    <template #actions>
      <MButton class="invite-notice__resume" variant="outlined" size="sm" icon="arrow_forward" :disabled="cancellingInvite" @click="$emit('resume')">
        {{ $t('connections.remote_invite_resume') }}
      </MButton>
      <MButton variant="outlined" size="sm" :loading="cancellingInvite" :disabled="cancellingInvite" @click="cancelRemoteInvite(activeInviteId)">
        {{ $t('connections.remote_invite_cancel') }}
      </MButton>
    </template>
  </MBanner>
</template>

<style scoped>
.invite-notice.m-banner {
  container-type: inline-size;
  box-sizing: border-box;
  width: 100%;
  display: flex;
  align-items: center;
  gap: 8px;
  padding: 10px 12px;
  border-radius: 18px;
  margin-bottom: 8px;
}
.invite-notice :deep(.m-banner__icon) { flex: none; font-size: 20px; }
.invite-notice :deep(.m-banner__text) { flex: 1 1 auto; min-width: 0; overflow-wrap: anywhere; }
.invite-notice :deep(.m-banner__actions) { flex: none; max-width: 62%; gap: 6px; }
.invite-notice :deep(.m-btn) { min-width: 0; height: auto; min-height: var(--m-btn-h); white-space: normal; overflow-wrap: anywhere; }
.invite-notice :deep(.m-btn--outlined) { --m-btn-fg: currentColor; color: inherit; }
@container (max-width: 400px) or (max-width: 29em) {
  .invite-notice :deep(.m-btn) { padding-inline: 10px; }
  .invite-notice :deep(.invite-notice__resume .m-btn__lead) { display: none; }
}
@container (max-width: 320px) or (max-width: 23em) {
  .invite-notice :deep(.m-banner__icon) { display: none; }
  .invite-notice :deep(.m-btn) { padding-inline: 8px; }
}
@container (max-width: 19em) {
  .invite-notice :deep(.m-banner__actions) { flex-direction: column; align-items: stretch; }
}
</style>
