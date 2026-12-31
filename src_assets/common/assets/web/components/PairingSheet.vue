<template>
  <MSheet class="pin-pair-sheet" :persistent="pairingBusy" :model-value="showPairing" :title="sheetTitle" side="end" :close-label="$t('_common.close')" @update:model-value="(open) => !open && closePairing()" @close="finishSetupNavigation">
    <div ref="pairForm" class="pin-pair" @keydown.capture="navigatePin">
      <Teleport v-if="pairHeader" :to="pairHeader"><MIcon class="pin-pair__icon" :name="reviewing ? 'verified_user' : guidedInvite ? 'hub' : 'person_add'" /></Teleport>
      <MSeg v-if="!guidedInvite && !reviewing && !awaitingApproval" block :disabled="pairingBusy || inviteLoading || qrLoading" :model-value="pairMode" :label="$t('connections.pair_method')" :options="pairOptions" @update:model-value="setPairMode" />

      <RemoteInviteNotice v-if="showPairing && remotePairing && !inviteId" :pin="pin" @resume="resumePairing" />
      <div v-if="showQrPanel && remotePairing && !inviteId && prerequisite" class="pin-pair__qr pin-pair__setup">
        <div class="pin-pair__preview pin-pair__network" aria-hidden="true">
          <div class="pin-pair__diagram">
            <svg viewBox="0 0 200 140" fill="none" stroke="currentColor" stroke-width="2" stroke-dasharray="3 6" stroke-linecap="round">
              <path d="M34 112V56Q34 36 54 36H146Q166 36 166 56V112" />
            </svg>
            <span class="pin-pair__node"><MIcon :name="setupStep?.symbol || 'info'" /></span>
            <span class="pin-pair__host"><MIcon name="desktop_windows" /></span>
            <span class="pin-pair__phone"><MIcon name="mobile" /></span>
          </div>
        </div>
        <div class="pin-pair__details">
          <MChip class="pin-pair__scope" tone="tertiary" icon="hub">{{ qrLabel }}</MChip>
          <h3>{{ t('connections.' + (setupStep?.title || 'remote_access_title')) }}</h3>
          <p class="pin-pair__guide" role="status">{{ t('connections.' + prerequisite.reason) }}</p>
          <MButton v-if="setupStep" variant="outlined" :icon="setupStep.icon" @click="goToSetup">
            {{ t('connections.' + prerequisite.action) }}
          </MButton>
          <MButton v-else-if="prerequisite.retry"
            variant="outlined" icon="refresh" :loading="pin.loading.value" @click="pin.refreshClients()">{{ t('shell.pane_reload') }}</MButton>
        </div>
      </div>
      <div v-else-if="showQrPanel" id="pair-qr-panel" class="pin-pair__qr">
        <div class="pin-pair__preview">
          <img v-if="pairingImage" :src="pairingImage" class="pair-qr-image" :alt="qrLabel" data-redact="pin" />
          <MIcon v-else name="qr_code_scanner" />
        </div>
        <div class="pin-pair__details">
          <MChip class="pin-pair__scope" :tone="remotePairing ? 'tertiary' : 'info'" :icon="remotePairing ? 'hub' : 'lan'">{{ qrLabel }}</MChip>
          <div v-if="pairingImage" class="pin-pair__status">
            <p v-if="!remotePairing" class="pin-pair__qrpin" data-redact="pin">PIN <b>{{ qrPin }}</b></p>
            <span class="pin-pair__expiry"><MIcon name="schedule" />{{ $t('pin.qr_expires_in', { seconds: remotePairing ? inviteSeconds : qrRemaining }) }}</span>
          </div>
          <p class="pin-pair__guide">
            <MIcon :name="remotePairing ? 'shield' : 'info'" />
            {{ $t(remotePairing ? 'connections.remote_invite_help' : 'pin.qr_pairing_warning') }}
          </p>
          <p v-if="!remotePairing && qrError" class="pin-pair__error" role="alert">{{ qrError }}</p>
          <div class="pin-pair__actions">
            <MButton v-if="!remotePairing" variant="outlined" :icon="qrActive ? 'refresh' : 'qr_code_2'" :loading="qrLoading" :disabled="qrLoading" @click="generateQrCode">{{ $t(qrActive ? 'pin.qr_refresh' : 'pin.qr_generate') }}</MButton>
            <MButton v-else-if="!inviteImage" variant="outlined" icon="qr_code_2" :loading="inviteLoading" :disabled="cancellingInvite || !!activeInviteId" @click="generateInvite">{{ $t('pin.qr_generate_remote') }}</MButton>
            <template v-else>
              <MButton variant="outlined" icon="content_copy" @click="copyInvite">{{ $t('shell.copy_link') }}</MButton>
              <MButton variant="outlined" :disabled="pairingBusy" @click="clearInvite()">{{ $t('connections.remote_invite_cancel') }}</MButton>
            </template>
          </div>
        </div>
      </div>

      <div v-if="inviteId && !showQrPanel" class="pin-pair__invite">
        <p v-if="!inviteImage && !reviewing && !showPinForm && !awaitingApproval" class="pin-pair__hint" role="status">{{ t('connections.remote_invite_recovered') }}</p>
        <p v-if="awaitingApproval && !reviewing" class="pin-pair__hint" role="status">{{ t('connections.pair_sent') }}</p>
        <RemoteApprovalCard v-for="client in inviteApprovals" :key="client.remoteEnrollment.requestId"
          :client="client" :disabled="pairingBusy || blocked" @review="emit('approve', $event)" />
        <div class="pin-pair__actions">
          <p v-if="inviteSeconds" class="pin-pair__hint">{{ $t('pin.qr_expires_in', { seconds: inviteSeconds }) }}</p>
          <MButton variant="outlined" :disabled="pairingBusy || blocked" @click="clearInvite()">{{ $t('connections.remote_invite_cancel') }}</MButton>
        </div>
      </div>

      <div v-if="showPinForm" id="pair-pin-panel" role="tabpanel" class="pin-pair__pin" tabindex="-1" autofocus @focus.self="focusPad">
        <div class="pin-pair__details">
          <p class="pin-pair__hint">{{ $t(needsPinChoice ? 'connections.pin_choose_device' : consentInvite ? 'connections.remote_invite_consent' : 'connections.pin_help') }}</p>
          <div v-if="pinRequests.length > 1 || needsPinChoice" class="pin-pair__requests" role="group" :aria-label="$t('pin.device_name')" data-redact="client">
            <MButton v-for="request in pinRequests" :key="request.id" :disabled="pairingBusy" :selected="selectedRequest?.id === request.id" variant="tonal" @click="chooseRequest(request)">
              {{ request.device_name }} · {{ request.id.slice(0, 6) }} · {{ pairingSource(request.source, t) }}
            </MButton>
          </div>
          <p v-if="selectedRequest" class="pin-pair__hint" data-redact="client"><bdi>{{ pairingSource(selectedRequest.source, t) }}</bdi></p>
          <div class="pin-pair__name" data-redact="client">
            <MField v-model="pairingDeviceName" :label="$t('pin.device_name')" :disabled="pairingBusy || !selectedRequest" @keydown.enter.prevent="consentInvite ? focusPairSubmit() : submitPairing()" />
          </div>
        </div>
        <MPinPad v-if="showPairing && !blocked" data-redact="pin" @complete="focusPairSubmit" v-model="pinValue" :length="PIN_LENGTH" label="PIN" :backspace-label="$t('pin.delete_digit')" :disabled="pairingBusy || !selectedRequest" />
        <p v-if="clientError" class="pin-pair__error" role="alert">{{ clientError }}</p>
        <div ref="inlineSubmit" class="pin-pair__submit"></div>
      </div>
    </div>
    <template v-if="showPinForm" #actions>
      <Teleport :to="inlineSubmit" :disabled="!inlineSubmit || !widePin">
        <MButton v-if="consentInvite" variant="outlined" class="pin-consent-cancel" :disabled="pairingBusy" @click="closePairing()">{{ $t('_common.cancel') }}</MButton>
        <MButton class="pin-pill" :class="{ 'pin-consent-submit': consentInvite }" :icon="consentInvite ? 'verified_user' : 'check'" @keydown.up.prevent="focusPad" @keydown.enter="$event.repeat && $event.preventDefault()" :loading="pairingBusy" :disabled="!pairReady" @click="submitPairing">{{ $t(consentInvite ? 'connections.remote_invite_pair' : 'pin.send') }}</MButton>
      </Teleport>
    </template>
  </MSheet>
</template>

<script setup>
import { computed, nextTick, onMounted, onScopeDispose, ref, watch } from 'vue'
import { useI18n } from 'vue-i18n'
import { MButton, MChip, MField, MIcon, MPinPad, MSeg, MSheet } from 'foundation-ui/vue'
import RemoteApprovalCard from './RemoteApprovalCard.vue'
import RemoteInviteNotice from './RemoteInviteNotice.vue'
import { usePendingPin } from '../composables/usePendingPin.js'
import { useRemoteInvite } from '../composables/useRemoteInvite.js'
import { useQrPair } from '../composables/useQrPair.js'
import { navigatePin, watchPairingPad } from '../utils/pinNavigation.js'
import { PIN_LENGTH, approvalsForInvite, canSubmitPairing, invitePrerequisite, pairingSource } from '../utils/pairing.js'

const props = defineProps({
  pin: { type: Object, required: true },
  guided: Boolean,
  blocked: Boolean,
})
const emit = defineEmits(['approve', 'granted', 'notice', 'paired', 'setup'])
const { t } = useI18n()
const { pin } = props
const { clients, remoteConnectLoaded, remoteConnect, activeInviteId, clientError, pairingDeviceName, cancellingInvite, pairClient } = pin
const say = text => emit('notice', text)
const showPairing = ref(false)
const pairMode = ref('pin')
const pinValue = ref('')
const pairingBusy = ref(false)
const pairForm = ref(null)
const pairHeader = computed(() => pairForm.value?.closest('dialog')?.querySelector('.m-sheet__head'))
const inlineSubmit = ref(null)
const widePin = ref(false)
// CSS decides whether the button has space beside the keypad. Observing its
// slot also catches text-size changes that leave the window width unchanged.
watch(inlineSubmit, (slot, _, cleanup) => {
  widePin.value = false
  if (!slot || typeof ResizeObserver !== 'function') return
  const observer = new ResizeObserver(([entry]) => {
    widePin.value = entry.contentRect.width > 0
  })
  observer.observe(slot)
  cleanup(() => observer.disconnect())
})

const { qrDataUrl, qrPin, qrRemaining, qrLoading, qrError, qrPaired, qrActive, generateQrCode, cancelQrCode } = useQrPair()

// ---- Pairing ----
const setupSteps = {
  1: { title: 'remote_status_not_configured', symbol: 'dns', icon: 'add' },
  2: { title: 'remote_custom_unbound', symbol: 'link_off', icon: 'link' },
  3: { title: 'remote_service_off', symbol: 'power_settings_new', icon: 'settings' },
}
const prerequisite = computed(() => invitePrerequisite(remoteConnect.value, remoteConnectLoaded.value))
const setupStep = computed(() => setupSteps[prerequisite.value?.step])
watch(() => showPairing.value && remotePairing.value && !inviteId.value && prerequisite.value?.retry, (retry, _, cleanup) => {
  if (!retry) return
  const timer = setInterval(() => {
    if (!document.hidden && !pin.loading.value && !pin.remoteConnectSaving.value) void pin.refreshClients()
  }, 4000)
  cleanup(() => clearInterval(timer))
})
let setupAfterClose = null
function goToSetup() {
  const step = prerequisite.value?.step
  if (!step || setupAfterClose) return
  setupAfterClose = step
  // MSheet normally pops its entry after closing. In Panel that delayed Back
  // can undo the next navigation, so consume the sheet entry while it owns it.
  if (window.history?.state?.sheetOpen) window.history.back()
  else void closePairing()
}
function finishSetupNavigation() {
  if (!setupAfterClose || showPairing.value) return
  const step = setupAfterClose
  setupAfterClose = null
  emit('setup', step)
}
const submittedInvite = ref('')
const { inviteId, image: inviteImage, remaining: inviteSeconds, loading: inviteLoading, generate: generateInvite,
  clear: clearInvite, copy: copyInvite, pause: pauseInvite, resume: resumeInvite } = useRemoteInvite(t, say, pin, id =>
    submittedInvite.value === id)
const remotePairing = computed(() => pairMode.value === 'remote')
const qrLabel = computed(() => t(remotePairing.value ? 'pin.qr_remote' : 'pin.qr_pairing'))
// A status refresh can temporarily make invitations unavailable. Keep the tab order stable.
const guidedInvite = computed(() => props.guided && remotePairing.value)
const pairOptions = computed(() => {
  const disabled = !props.guided && !!inviteId.value
  const modes = [
    { value: 'pin', label: t('pin.pin_pairing'), icon: 'dialpad', disabled },
    { value: 'qr', label: t('pin.qr_pairing'), icon: 'qr_code_2', disabled },
  ]
  if (!props.guided) {
    modes.push({ value: 'remote', label: t('pin.qr_remote'), icon: 'hub' })
  }
  return modes
})
const pendingApprovals = computed(() => clients.value.filter(client => client.remoteEnrollment))
const inviteApprovals = computed(() => approvalsForInvite(pendingApprovals.value, inviteId.value))
const reviewing = computed(() => inviteApprovals.value.length > 0)
const pinActive = computed(() => showPairing.value && !reviewing.value && (pairMode.value === 'pin' || (remotePairing.value && !!inviteId.value)))
const { requests: pinRequests, selected: selectedRequest, choose: chooseRequest } =
  usePendingPin(pinActive, inviteId, pinValue, pairingDeviceName)
// A wrong PIN can lead to a new request before this invitation expires.
const awaitingApproval = computed(() => !!inviteId.value && submittedInvite.value === inviteId.value && !pinRequests.value.length)
const consentInvite = computed(() => {
  const request = selectedRequest.value
  return remoteConnect.value.canApproveEnrollment && request?.source?.kind === 'overlay' && request.source.invited
    ? request.inviteId : undefined
})
const submittedRequest = ref('')
// Several devices can scan one code. Only show undo for the request we submitted.
watch(clients, list => {
  if (!submittedRequest.value || !remoteConnect.value.canApproveEnrollment) return
  const client = list.find(item => item.recentRemoteApproval?.pairingId === submittedRequest.value)
  if (!client) return
  submittedRequest.value = ''
  if (!showPairing.value && !props.blocked) emit('granted', client)
})
// Keep polling while the code is visible. Only matching requests open the keypad.
const showPinForm = computed(() => !reviewing.value && !awaitingApproval.value && (pairMode.value === 'pin' ||
  (remotePairing.value && !!inviteId.value && pinRequests.value.length > 0)))
const showQrPanel = computed(() => !reviewing.value && !awaitingApproval.value && !showPinForm.value &&
  !(remotePairing.value && inviteId.value && !inviteImage.value))
watch(reviewing, pending => {
  if (pending && (qrActive.value || qrLoading.value)) void cancelQrCode()
})
// A matching request is the first proof the invited device reached this host.
watch(pinRequests, requests => {
  if (guidedInvite.value && inviteId.value && requests.length) pairMode.value = 'pin'
})
watch(inviteId, (id, previous) => {
  if (props.guided && previous && !id && showPairing.value && !remotePairing.value) {
    // Never fall back to an unrelated LAN request when the temporary invitation expires.
    if (qrActive.value || qrLoading.value) void cancelQrCode()
    pairMode.value = 'remote'
  }
})
const needsPinChoice = computed(() => pinRequests.value.length > 0 && !selectedRequest.value)
const pairReady = computed(() => !!selectedRequest.value && canSubmitPairing(pinValue.value, pairingDeviceName.value))
const focusPad = () => pairForm.value?.querySelector(needsPinChoice.value ? '.pin-pair__requests .m-btn' : '.m-pin__key')?.focus()
watch([needsPinChoice, selectedRequest], ([picking, target], [wasPicking, previous]) => {
  if (!pinActive.value || pairingBusy.value || props.blocked) return
  if (picking !== wasPicking || (!previous && target)) focusPad()
}, { flush: 'post' })
const focusPairSubmit = async () => {
  await nextTick()
  if (pairReady.value) pairForm.value?.closest('dialog')?.querySelector('.pin-pill')?.focus()
}
// Move focus off the sheet's Close button when the invitation changes steps.
watch([showPairing, pairMode, inviteImage, showPinForm], ([open, mode], _, cleanup) => {
  if (!open || mode === 'qr') return
  const frame = requestAnimationFrame(() => {
    const form = pairForm.value
    if (!form?.closest('dialog')?.open || form.contains(document.activeElement)) return
    if (showPinForm.value) focusPad()
    else form.querySelector('.pin-pair__details .m-btn:not(:disabled)')?.focus({ preventScroll: true })
  })
  cleanup(() => cancelAnimationFrame(frame))
}, { flush: 'post' })
let resumeVersion = 0
async function resumePairing() {
  const id = activeInviteId.value
  if (!id || inviteId.value || cancellingInvite.value || pairingBusy.value) return
  const version = ++resumeVersion
  const refreshed = await pin.refreshClients()
  if (version !== resumeVersion) return
  const restored = refreshed && resumeInvite(id)
  if (!restored) {
    say(t('connections.remote_invite_error'))
    return
  }
  submittedInvite.value = restored.submitted ? id : ''
  pairMode.value = 'remote'
  showPairing.value = true
}
const openPairing = (mode = 'pin') => {
  if (showPairing.value) return
  if (mode === 'remote' && activeInviteId.value) return resumePairing()
  resumeVersion++
  clientError.value = ''
  qrError.value = ''
  pinValue.value = ''
  pairMode.value = mode
  showPairing.value = true
}
const closePairing = async (handover = false) => {
  resumeVersion++
  if (handover) clearInvite(false)
  else pauseInvite()
  showPairing.value = false
  pinValue.value = ''
  if (qrActive.value || qrLoading.value) await cancelQrCode()
}
watch(() => showPairing.value && !props.blocked, (open, _, cleanup) => {
  if (open) cleanup(watchPairingPad(() => pairForm.value, () => {
    if (!pairingBusy.value) void closePairing()
  }))
})
const setPairMode = (mode) => {
  if (mode === pairMode.value || (inviteId.value && !props.guided) || inviteLoading.value || qrLoading.value || pairingBusy.value) return
  if (mode === 'remote' && activeInviteId.value) {
    if (qrActive.value) void cancelQrCode()
    void resumePairing()
    return
  }
  resumeVersion++
  if (qrActive.value) void cancelQrCode()
  pairMode.value = mode
}
const submitPairing = async () => {
  if (!showPinForm.value || !pairReady.value || pairingBusy.value) return
  const request = selectedRequest.value
  const invitation = consentInvite.value
  if (inviteId.value && invitation !== inviteId.value) return
  pairingBusy.value = true
  try {
    if (await pairClient(pinValue.value, pairingDeviceName.value.trim(), request.id, invitation)) {
      // PIN acceptance starts the handshake. Approval is confirmed only by a matching receipt.
      submittedRequest.value = invitation ? request.id : ''
      submittedInvite.value = invitation || ''
      await closePairing()
      say(t('connections.pair_sent'))
      emit('paired')
    } else pinValue.value = ''
  } finally {
    pairingBusy.value = false
  }
}

const pairingImage = computed(() => remotePairing.value ? inviteImage.value : (qrActive.value ? qrDataUrl.value : ''))
const sheetTitle = computed(() => {
  if (consentInvite.value) return t('connections.remote_step_invite')
  if (reviewing.value) return t('connections.remote_enrollment_approve')
  if (!props.guided) return t('connections.add')
  return guidedInvite.value ? '④ ' + t('connections.remote_step_invite') : '⑤ ' + t('connections.remote_step_pair')
})
watch(qrPaired, async (paired) => {
  if (paired && showPairing.value && !reviewing.value && pairMode.value === 'qr') {
    await closePairing()
    emit('paired')
    say(t('pin.qr_paired_success'))
  }
})

// The desktop panel normally replaces its frame with about:blank when hidden.
// Only signal that the document is needed; no pairing data crosses the frame.
function retainFrame(active) {
  if (window.isTauri && window.parent !== window) {
    window.parent.postMessage({ type: 'foundation-pairing-active', active }, '*')
  }
}
watch(() => !!(showPairing.value || inviteLoading.value || activeInviteId.value || props.blocked), retainFrame, { immediate: true })
function reconcile() {
  if (!document.hidden && !props.guided && !pin.loading.value && !pairingBusy.value) void pin.refreshClients()
}
onMounted(() => document.addEventListener('visibilitychange', reconcile))
onScopeDispose(() => {
  resumeVersion++
  document.removeEventListener('visibilitychange', reconcile)
  retainFrame(false)
})
defineExpose({ openPairing, closePairing, resumePairing, showPairing, inviteId, pairingBusy })
</script>
