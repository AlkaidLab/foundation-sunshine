<template>
  <div class="pin-page">
    <MPage :title="$t('connections.remote_access_title')" :updated="clientsAt" :refreshing="loading || remoteConnectSaving" refreshable :locale="String(locale)" @refresh="refreshClients()">
      <div class="remote-help-actions">
        <MButton class="remote-help-action" variant="text" icon="help" @click="helpOpen = true">{{ $t('connections.remote_help_title') }}</MButton>
        <MButton class="remote-help-action" variant="text" icon="verified_user" @click="securityOpen = true">{{ $t('connections.remote_security_title') }}</MButton>
        <MButton class="remote-help-action" variant="text" icon="handshake" :title="relay.title" aria-haspopup="dialog" @click="relayOpen = true">{{ relay.button }}</MButton>
      </div>
      <RemoteInviteNotice v-if="!pairSheet?.showPairing" :pin="pin" @resume="pairSheet.resumePairing()" />
      <MBanner v-if="listError" tone="error" icon="error">{{ listError }}</MBanner>
      <MBanner v-if="remoteConnectMessage" :tone="remoteConnectMessageTone">{{ remoteConnectMessage }}</MBanner>
      <MBanner v-if="nodeDraftConflict" tone="warn">{{ $t('connections.remote_custom_conflict') }} <MButton variant="text" :disabled="remoteConnectSaving" @click="discardNodeDraft">{{ $t('connections.remote_custom_discard') }}</MButton></MBanner>
      <MSection :title="`① ${$t('connections.remote_custom_add_nodes')}`" ref="addStep" class="remote-setup-step" tabindex="-1">
        <template #action><MChip v-if="remoteConnect.savedPeers.length" tone="ok" icon="check_circle" role="status">{{ $t('connections.remote_step_nodes_added') }}</MChip></template>
        <MButton variant="tonal" icon="add" :disabled="!remoteConnectLoaded || remoteConnectSaving || editingNodeKey !== null || nodeDraft.length >= MAX_SAVED_NODES" @click="openAddNode">{{ $t('connections.remote_custom_add_nodes') }}</MButton>
      </MSection>
      <MSection :title="`② ${$t('connections.remote_custom_bound_title')}`" ref="bindStep" class="remote-setup-step" tabindex="-1">
        <template #action><MChip v-if="remoteConnect.customPeers.length" tone="ok" icon="check_circle" role="status">{{ $t('connections.remote_step_nodes_bound') }}</MChip></template>
        <MBanner v-if="startupPeer" tone="info">
          {{ $t('connections.remote_access_peer_override') }}
          <code>{{ maskEasyTierPeer(startupPeer) }}</code>
          <MChip v-if="peerStatuses.has(startupPeer)" :tone="peerStatuses.get(startupPeer).tone" role="status">{{ $t(peerStatuses.get(startupPeer).key) }}</MChip>
        </MBanner>
        <MEmpty v-if="!nodeDraft.length && !startupPeer" icon="dns" :title="$t(remoteConnect.peerOverridden ? 'connections.remote_access_peer_override' : 'connections.remote_status_not_configured')" />
        <div v-else class="pin-peer-list">
          <div v-for="(node, index) in nodeDraft" :key="node.key" class="pin-peer-row">
            <div class="pin-peer-row__body">
              <div class="pin-peer-row__title">
                {{ index + 1 }} · {{ $t(boundIndex(node.peer) === 0 ? 'connections.remote_custom_primary' : boundIndex(node.peer) > 0 ? 'connections.remote_custom_backup' : 'connections.remote_custom_unbound') }}
                <template v-if="editingNodeKey !== node.key && node.peer !== startupPeer && peerStatuses.has(node.peer)">
                  <MChip :tone="peerStatuses.get(node.peer).tone" role="status">{{ $t(peerStatuses.get(node.peer).key) }}</MChip>
                  <span v-if="peerStatuses.get(node.peer).lastFailure"> · {{ $t('connections.remote_peer_last_failure') }}</span>
                </template>
              </div>
              <div v-if="editingNodeKey === node.key" class="pin-peer-row__edit-fields">
                <MField v-model="editingNodeName" type="text" autocomplete="off" :label="$t('connections.remote_custom_name_optional')" :placeholder="$t('connections.remote_custom_name_placeholder')" :error="editingNodeNameError" :disabled="remoteConnectSaving" />
                <MField v-model="editingNodeAddress" type="text" autocomplete="off" :label="$t('connections.remote_custom_url')" :placeholder="$t('connections.remote_custom_placeholder')" :error="editingNodeError" :disabled="remoteConnectSaving" />
              </div>
              <div v-else class="pin-peer-row__address-block">
                <span v-if="node.name" class="pin-peer-row__name">{{ node.name }}</span>
                <code class="pin-peer-row__address" :aria-label="$t('connections.remote_custom_url')">{{ maskEasyTierPeer(node.peer) }}</code>
              </div>
            </div>
            <div class="pin-peer-row__actions">
              <template v-if="editingNodeKey === node.key">
                <MButton variant="text" size="sm" @click="cancelEditNode">{{ $t('_common.cancel') }}</MButton>
                <MButton variant="tonal" size="sm" :disabled="!!editingNodeError || !!editingNodeNameError || remoteConnectSaving" @click="saveEditedNode">{{ $t('_common.save') }}</MButton>
              </template>
              <template v-else>
                <MButton v-if="boundIndex(node.peer) > 0" variant="tonal" size="sm" icon="flag" :aria-label="$t('connections.remote_custom_make_primary')" :data-tip="$t('connections.remote_custom_make_primary')" :disabled="remoteConnectSaving" @click="makePrimary(node.key)" />
                <MButton variant="tonal" size="sm" :selected="isBound(node.peer)" :disabled="remoteConnectSaving || (!isBound(node.peer) && boundPeersDraft.length >= 3)" @update:selected="(selected) => selected ? bindNode(node.key) : unbindNode(node.key)">{{ $t(isBound(node.peer) ? 'connections.remote_custom_unbind' : 'connections.remote_custom_bind') }}</MButton>
                <MButton variant="text" size="sm" icon="edit" :aria-label="$t('connections.remote_custom_edit')" :data-tip="$t('connections.remote_custom_edit')" :disabled="remoteConnectSaving || editingNodeKey !== null" @click="editNode(node)" />
                <MButton variant="text" size="sm" icon="delete" :aria-label="$t('connections.remote_custom_remove')" :data-tip="$t('connections.remote_custom_remove')" :disabled="remoteConnectSaving" @click="removeNode(node.key)" />
              </template>
            </div>
          </div>
        </div>
        <MFooter>{{ $t('connections.remote_custom_bound_count', { count: boundPeersDraft.length }) }}</MFooter>
        <MBanner v-if="stopBlocked" tone="warn">{{ $t('connections.remote_access_switch_override') }}</MBanner>
        <MBanner v-if="queryFailure" tone="warn" icon="warning">{{ $t('connections.remote_peer_query_failed', { code: queryFailure }) }}</MBanner>
        <MBanner v-if="peerFailure" tone="warn" icon="warning">{{ $t(peerFailureKey) }}</MBanner>
        <MBanner v-if="boundPeersDirty && remoteConnect.enabled && boundPeersDraft.length" tone="warn">{{ $t('connections.remote_custom_apply_warning') }}</MBanner>
        <div v-if="nodeDraftDirty && !nodeDraftConflict" class="pin-peer-list__footer"><MButton variant="text" :disabled="remoteConnectSaving" @click="discardNodeDraft">{{ $t('connections.remote_custom_discard') }}</MButton><MButton variant="filled" :loading="remoteConnectSaving" :disabled="!nodeDraftCanSave" @click="saveNodeDraft">{{ $t(remoteConnect.enabled && boundPeersDirty ? 'connections.remote_custom_save_apply' : 'connections.remote_custom_save_draft') }}</MButton></div>
      </MSection>
      <MSection :title="`③ ${$t('connections.remote_access_title')}`" ref="enableStep" class="remote-setup-step" tabindex="-1">
        <template #action><MChip v-if="remoteServiceStatus" :tone="remoteServiceStatus.tone" :icon="remoteServiceStatus.icon" role="status">{{ $t(remoteServiceStatus.key) }}</MChip></template>
        <MGroup><MSwitchItem :model-value="remoteConnect.enabled" :title="$t('connections.remote_access_enable')" :info="$t(remoteSwitchInfo)" :disabled="remoteSwitchDisabled" @update:model-value="setRemoteConnectEnabled" /></MGroup>
      </MSection>
      <MSection :title="`④ ${$t('connections.remote_step_invite')}`">
        <MGroup>
          <MItem action :disabled="remoteConnectSaving" icon="hub" :title="$t('connections.remote_invite')" :text="$t('connections.remote_step_invite_hint')" @click="pairSheet.openPairing('remote')"><template #trail><MIcon name="chevron_right" /></template></MItem>
        </MGroup>
      </MSection>
      <MSection :title="`⑤ ${$t('connections.remote_step_pair')}`">
        <RemoteApprovalCard v-for="client in pendingApprovals" :key="client.remoteEnrollment.requestId" :client="client" @review="reviewApproval" />
        <MGroup class="pin-net">
          <MItem action icon="dialpad" :title="$t('connections.add')" :text="$t('connections.remote_step_pair_hint')" @click="pairSheet.openPairing('pin')"><template #trail><MIcon name="chevron_right" /></template></MItem>
          <MItem href="/pin" icon="devices" :title="$t('navbar.clients')" :text="$t('connections.manage_clients')"><template #trail><MIcon name="chevron_right" /></template></MItem>
        </MGroup>
      </MSection>
    </MPage>
    <PairingSheet ref="pairSheet" guided :pin="pin" @setup="focusSetup" @notice="showNotice" @paired="refreshClients" @approve="reviewApproval" @granted="reviewApproval" />
    <MSnackbar v-model="noticeOpen" :message="notice" />
    <MDialog v-model="helpOpen" class="remote-help-dialog" :title="$t('connections.remote_help_title')" icon="help" tone="info">
      <ol class="remote-help-steps">
        <li v-for="(step, index) in helpSteps" :key="index"><span class="remote-help-step-number">{{ index + 1 }}</span><span>{{ step }}</span></li>
      </ol>
      <template #actions><MButton variant="tonal" @click="helpOpen = false">{{ $t('_common.close') }}</MButton></template>
    </MDialog>
    <MDialog v-model="relayOpen" class="remote-help-dialog remote-relay-dialog" :title="relay.button" icon="handshake" tone="info">
      <p>{{ relay.current }}</p>
      <p>{{ relay.model }}</p>
      <p>{{ relay.invitation }}</p>
      <div class="remote-relay-contact">
        <span>{{ relay.contact }}</span>
        <bdi dir="ltr">{{ relayEmail }}</bdi>
        <MButton variant="text" icon="content_copy" @click="copyRelayEmail">{{ $t('_common.copy') }}</MButton>
        <span role="status">{{ relayCopyMessage ? $t(relayCopyMessage) : '' }}</span>
      </div>
      <template #actions><MButton variant="tonal" @click="relayOpen = false">{{ $t('_common.close') }}</MButton></template>
    </MDialog>
    <MDialog v-model="securityOpen" class="remote-help-dialog remote-security-dialog" :title="$t('connections.remote_security_title')" icon="verified_user" tone="info">
      <ol class="remote-help-security">
        <li v-for="(item, index) in securityNotes" :key="index"><span class="remote-help-security-number">{{ index + 1 }}</span><span>{{ item }}</span></li>
      </ol>
      <div class="remote-help-notices">
        <section class="remote-help-notice-group">
          <h3 class="remote-help-subheading">{{ $t('connections.remote_security_connection_title') }}</h3>
          <p class="remote-help-notice-warning"><MIcon name="lan" aria-hidden="true" /><span>{{ $t('connections.remote_help_direct_only') }}</span></p>
        </section>
        <section class="remote-help-notice-group">
          <h3 class="remote-help-subheading">{{ $t('connections.remote_security_status_title') }}</h3>
          <p><MIcon name="info" aria-hidden="true" /><span>{{ $t('connections.remote_help_status_note') }}</span></p>
        </section>
      </div>
      <template #actions><MButton variant="tonal" @click="securityOpen = false">{{ $t('_common.close') }}</MButton></template>
    </MDialog>
    <MSheet :model-value="addNodeOpen" :title="$t('connections.remote_custom_add_nodes')" side="end" :close-label="$t('_common.close')" @update:model-value="(open) => !open && closeAddNode()">
      <div class="pin-custom-peer-editor">
        <MBanner tone="info" icon="verified_user"><strong>{{ $t('connections.remote_custom_technology') }}</strong><br>{{ $t('connections.remote_custom_secure_mode_required') }}</MBanner>
        <MBanner v-if="nodeDraftConflict" tone="warn">{{ $t('connections.remote_custom_conflict') }}</MBanner>
        <MField v-model="newNodeName" :label="$t('connections.remote_custom_name_optional')" :placeholder="$t('connections.remote_custom_name_placeholder')" :error="newNodeNameError" :disabled="remoteConnectSaving" />
        <MField v-model="newNodeAddress" :label="$t('connections.remote_custom_url')" :placeholder="$t('connections.remote_custom_placeholder')" :error="newNodeError" :disabled="remoteConnectSaving" />
        <div class="pin-custom-peer-editor__actions">
          <MButton variant="text" icon="add" :disabled="remoteConnectSaving" @click="openBatchNodes">{{ $t('connections.remote_custom_add_multiple') }}</MButton>
          <MButton class="remote-help-action" variant="text" icon="handshake" :title="relay.title" aria-haspopup="dialog" @click="relayOpen = true">{{ relay.button }}</MButton>
        </div>
      </div>
      <template #actions>
        <MButton variant="text" @click="closeAddNode">{{ $t('_common.cancel') }}</MButton>
        <MButton class="pin-pill" :disabled="!!newNodeError || !!newNodeNameError || remoteConnectSaving" @click="addSingleNode">{{ $t('connections.remote_custom_add_to_list') }}</MButton>
      </template>
    </MSheet>
    <MSheet :model-value="batchNodesOpen" :title="$t('connections.remote_custom_add_multiple')" side="end" :close-label="$t('_common.close')" @update:model-value="(open) => !open && closeBatchNodes()"><div class="pin-custom-peer-editor"><MFooter>{{ $t('connections.remote_custom_batch_help', { count: Math.max(0, MAX_SAVED_NODES - nodeDraft.length) }) }}</MFooter><MField v-model="batchNodeInput" type="textarea" :rows="5" :label="$t('connections.remote_custom_batch_input')" :disabled="remoteConnectSaving" /><MButton variant="filled" icon="search" :disabled="remoteConnectSaving" @click="parseBatchNodes">{{ $t('connections.remote_custom_identify') }}</MButton><div v-if="batchCandidates.length" class="pin-batch-candidates"><label v-for="candidate in batchCandidates" :key="candidate.key" class="pin-batch-candidate"><input v-model="candidate.selected" type="checkbox" :disabled="!candidate.peer || candidate.duplicate || (!candidate.selected && batchSelectedCount >= MAX_SAVED_NODES - nodeDraft.length)" /><span><strong>{{ candidate.peer || candidate.raw }}</strong></span></label></div></div><template #actions><MButton variant="text" @click="closeBatchNodes">{{ $t('_common.cancel') }}</MButton><MButton class="pin-pill" :disabled="!batchSelectedCount || remoteConnectSaving" @click="addBatchNodes">{{ $t('connections.remote_custom_add_selected', { count: batchSelectedCount }) }}</MButton></template></MSheet>
    <ConfirmDialog :show="clearNodesConfirm" dialog-id="clear-remote-nodes" :title="$t('connections.remote_custom_clear_title')" title-icon="warning" tone="danger" :close-label="$t('_common.close')" @close="clearNodesConfirm = false"><p>{{ $t('connections.remote_custom_clear_warning') }}</p><template #actions><MButton variant="text" @click="clearNodesConfirm = false">{{ $t('_common.cancel') }}</MButton><MButton variant="danger" :disabled="!nodeDraftCanSave" @click="confirmSaveNodeDraft">{{ $t('connections.remote_custom_clear_confirm') }}</MButton></template></ConfirmDialog>
    <ConfirmDialog :show="startConfirm" dialog-id="start-remote-connect" :title="$t('connections.remote_access_enable')" :close-label="$t('_common.close')" @close="startConfirm = false">
      <p>{{ $t('connections.remote_start_unsaved') }}</p>
      <template #actions>
        <MButton variant="text" @click="startConfirm = false">{{ $t('_common.cancel') }}</MButton>
        <MButton variant="filled" :disabled="remoteSwitchDisabled" @click="confirmStart">{{ $t('connections.remote_start_save') }}</MButton>
      </template>
    </ConfirmDialog>
    <MBanner v-if="!remoteConnectLoaded && !loading" tone="warn">{{ $t('connections.remote_access_unavailable') }}</MBanner>
  </div>
</template>

<script setup>
import { computed, inject, ref, watch } from 'vue'
import { useI18n } from 'vue-i18n'
import { MBanner, MButton, MChip, MDialog, MEmpty, MField, MFooter, MGroup, MIcon, MItem, MPage, MSection, MSheet, MSnackbar, MSwitchItem, remoteTexts } from 'foundation-ui/vue'
import PairingSheet from '../components/PairingSheet.vue'
import RemoteApprovalCard from '../components/RemoteApprovalCard.vue'
import ConfirmDialog from '../components/common/ConfirmDialog.vue'
import { usePin } from '../composables/usePin.js'
import RemoteInviteNotice from '../components/RemoteInviteNotice.vue'
import { MAX_SAVED_NODES, useRemotePeerDraft } from '../composables/useRemotePeerDraft.js'
import { useRemotePeerStatus } from '../composables/useRemotePeerStatus.js'
import { maskEasyTierPeer } from '../utils/easyTierPeer.js'

const { t, locale } = useI18n({ useScope: 'global' })
const relay = computed(() => remoteTexts(locale.value).relay)
const helpOpen = ref(false)
const relayOpen = ref(false)
const relayEmail = 'alkaidlab@sky-hua.xyz'
const relayCopyMessage = ref('')
watch(relayOpen, () => { relayCopyMessage.value = '' })
async function copyRelayEmail() {
  try {
    await navigator.clipboard.writeText(relayEmail)
    relayCopyMessage.value = '_common.copied'
  } catch {
    relayCopyMessage.value = 'apps.copy_failed_manual'
  }
}
const securityOpen = ref(false)
const helpSteps = computed(() => t('connections.remote_help_steps').split(/\r?\n/).map((step) => step.replace(/^\d+\.\s*/, '').trim()).filter(Boolean))
const securityNotes = computed(() => t('connections.remote_help_security').split(/\r?\n/).map((item) => item.replace(/^•\s*/, '').trim()).filter(Boolean))
const remoteServiceStatus = computed(() => {
  if (!remoteConnectLoaded.value) {
    return null
  }
  if (!remoteConnect.value.enabled && (remoteConnect.value.running || remoteConnect.value.applyPending)) {
    return { key: 'connections.remote_service_stopping', tone: 'warn', icon: 'sync' }
  }
  if (!remoteConnect.value.runtimeStateKnown) {
    return null
  }
  if (!remoteConnect.value.enabled) {
    return { key: 'connections.remote_service_off', tone: 'neutral', icon: 'power_settings_new' }
  }
  if (remoteConnect.value.applyPending) {
    return { key: 'connections.remote_service_applying', tone: 'warn', icon: 'sync' }
  }
  if (!remoteConnect.value.running) {
    return { key: 'connections.remote_access_starting', tone: 'warn', icon: 'sync' }
  }
  return { key: 'connections.remote_service_started', tone: 'ok', icon: 'check_circle' }
})
const pin = usePin(t)
const { clientsAt, loading, listError, remoteConnect, remoteConnectLoaded, remoteConnectSaving, remoteConnectMessage, remoteConnectMessageTone, refreshClients } = pin
const pairSheet = ref(null)
const notice = ref('')
const noticeOpen = ref(false)
function showNotice(message) {
  notice.value = message
  noticeOpen.value = true
}
const pendingApprovals = computed(() => remoteConnect.value.canApproveEnrollment
  ? pin.clients.value.filter(client => client.remoteEnrollment) : [])
async function reviewApproval(client) {
  const id = client.remoteEnrollment?.requestId || client.recentRemoteApproval?.requestId
  if (!remoteConnect.value.canApproveEnrollment || !/^[a-f0-9]{64}$/.test(id)) return
  // Hand off the temporary tunnel to the existing short-code confirmation and undo dialog.
  if (pairSheet.value?.showPairing) await pairSheet.value.closePairing(true)
  window.location.assign('/pin?remoteApproval=' + id)
}
const draft = useRemotePeerDraft(pin, t, () => {})
const {
  remoteSwitchDisabled, remoteSwitchInfo, setRemoteConnectEnabled, startConfirm, confirmStart,
  nodeDraft, boundPeersDraft, boundPeersDirty, nodeDraftDirty, nodeDraftConflict, nodeDraftCanSave,
  boundIndex, isBound, bindNode, unbindNode, makePrimary, removeNode,
  editingNodeKey, editingNodeAddress, editingNodeName, editingNodeError, editingNodeNameError,
  editNode, cancelEditNode, saveEditedNode,
  addNodeOpen, newNodeAddress, newNodeName, newNodeError, newNodeNameError,
  openAddNode, closeAddNode, addSingleNode,
  batchNodesOpen, batchNodeInput, batchCandidates, batchSelectedCount,
  openBatchNodes, closeBatchNodes, parseBatchNodes, addBatchNodes,
  clearNodesConfirm, stopBlocked, discardNodeDraft, saveNodeDraft, confirmSaveNodeDraft,
} = draft
const { peerStatuses, peerFailure, peerFailureKey, queryFailure, startupPeer, visible } = useRemotePeerStatus(pin, boundPeersDraft)
const webShell = inject('webShell', null)
const addStep = ref(null)
const bindStep = ref(null)
const enableStep = ref(null)
function focusSetup(step) {
  // A node still in the local draft needs binding or saving, not a duplicate entry.
  if (step === 1 && nodeDraft.value.length) step = 2
  const section = [addStep, bindStep, enableStep][step - 1]?.value?.$el
  if (!section) return
  section.focus({ preventScroll: true })
  section.scrollIntoView({ block: 'center' })
  if (step === 1 && remoteConnectLoaded.value && !remoteConnectSaving.value && editingNodeKey.value === null) {
    openAddNode()
  }
}
watch(() => [webShell?.pending?.value?.remoteSetupStep, remoteConnectLoaded.value, addStep.value], ([step, loaded, mounted]) => {
  if (!step || !loaded || !mounted) return
  webShell.pending.value = ''
  focusSetup(step)
}, { flush: 'post' })

// Only the client list can tell us when the host has finished applying a change.
watch(() => visible.value && (remoteConnect.value.applyPending || !!pin.activeInviteId.value), (pending, _, onCleanup) => {
  if (!pending) {
    return
  }
  const statusTimer = setInterval(() => {
    if ((remoteConnect.value.applyPending || pin.activeInviteId.value) && !loading.value && !remoteConnectSaving.value && !document.hidden) {
      void refreshClients()
    }
  }, 4000)
  onCleanup(() => clearInterval(statusTimer))
})
</script>
