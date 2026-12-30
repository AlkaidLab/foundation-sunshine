<script setup>
import { MBanner, MButton } from 'foundation-ui/vue'

const props = defineProps({ pin: { type: Object, required: true } })
const { activeInviteId, cancellingInvite, inviteCancelFailed, cancelRemoteInvite } = props.pin
</script>

<template>
  <MBanner v-if="activeInviteId" :key="activeInviteId" :tone="inviteCancelFailed ? 'error' : 'warn'" icon="qr_code_2">
    {{ $t(inviteCancelFailed ? 'connections.remote_invite_cancel_failed' : 'connections.remote_invite_active') }}
    <template #actions>
      <MButton variant="outlined" :loading="cancellingInvite" :disabled="cancellingInvite" @click="cancelRemoteInvite(activeInviteId)">
        {{ $t('connections.remote_invite_cancel') }}
      </MButton>
    </template>
  </MBanner>
</template>
