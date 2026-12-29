<template>
  <div class="pin-page">
    <MPage :title="$t('connections.title')" :updated="clientsAt" :refreshing="loading || remoteConnectSaving" refreshable :locale="String(locale)" @refresh="refreshClients()">
      <MBanner v-if="listError" tone="error" icon="error">{{ listError }}</MBanner>
      <MBanner v-else-if="clientError && !showPairing && !selectedClient && !confirmAction" tone="error" icon="error">{{ clientError }}</MBanner>

      <RemoteInviteNotice v-if="!showPairing" :pin="pin" />
      <MBanner v-if="remoteApprovalUnavailable" tone="warn">{{ $t('connections.remote_enrollment_unavailable') }}</MBanner>
      <MBanner v-if="remoteConnectMessage && !selectedClient && !remoteManagementOpen && !addNodeOpen && !batchNodesOpen" :tone="remoteConnectMessageTone">{{ remoteConnectMessage }}</MBanner>
      <div class="pin-pairing">
        <MPromo tone="secondary" icon="dialpad" :title="tx.pinPair" :text="tx.pinPairText" @click="openPairing('pin')" />
        <MPromo tone="secondary" icon="qr_code_2" :title="tx.qrPair" :text="tx.qrPairText" @click="openPairing('qr')" />
        <MPromo tone="secondary" icon="hub" :title="$t('connections.remote_access_title')" :text="remoteConnectSummary" @click="openRemotePage" />
      </div>

      <MSection v-if="pendingApprovals.length" :title="$t('connections.remote_enrollment_approve')">
        <MGroup>
          <MItem v-for="client in pendingApprovals" :key="client.uuid" icon="verified_user">
            <template #title><span data-redact="client">{{ client.name || $t('pin.unknown_client') }}</span> <bdi v-if="remoteConnect.canApproveEnrollment" data-redact="pin">{{ client.remoteEnrollment.code }}</bdi></template>
            <template #default><bdi data-redact="client">{{ pairingSource(client.remoteEnrollment.source, t) }}</bdi></template>
            <template #trail><MButton v-if="remoteConnect.canApproveEnrollment" variant="tonal" size="sm" @click="requestRemoteApproval(client)">{{ $t('connections.remote_enrollment_approve') }}</MButton></template>
          </MItem>
        </MGroup>
        <MFooter v-if="!remoteConnect.canApproveEnrollment">{{ $t('connections.remote_enrollment_panel_only') }}</MFooter>
      </MSection>

      <MBanner v-for="client in recentApprovals" :key="client.recentRemoteApproval.requestId" tone="info" icon="verified_user">
        <span data-redact="client">{{ $t('connections.remote_enrollment_granted', { name: client.name || $t('pin.unknown_client') }) }}</span>
        <bdi data-redact="pin">{{ client.recentRemoteApproval.code }}</bdi>
        <template #actions>
          <MButton variant="outlined" icon="undo" @click="showRecentApproval(client)">{{ $t('connections.remote_enrollment_undo') }}</MButton>
        </template>
      </MBanner>

      <MSection :title="$t('connections.paired')">
        <template #action><span class="pin-count">{{ clients.length }}</span></template>
        <MSkeleton v-if="(loading || !listed) && !clients.length" :rows="3" />
        <MEmpty v-else-if="!clients.length" icon="devices" :title="$t('connections.empty')" />
        <template v-else>
          <div class="pin-filter">
            <MField v-model="query" class="pin-filter__search" :label="tx.search" type="search" />
            <MSeg v-model="kind" class="pin-filter__kind" :label="tx.filter" :options="kindChoices" />
          </div>
          <MEmpty v-if="!shown.length" icon="search_off" :title="tx.noMatch" />
          <section v-for="group in listGroups" :key="group.kind" class="pin-group" :class="{ 'pin-group--stopped': group.kind === '__stopped' }">
            <h3 v-if="listGroups.length > 1" class="pin-group__title">{{ group.kind === '__stopped' ? $t('connections.stopped') : (tx[group.kind] || tx.other) }}<span class="pin-count">{{ group.items.length }}</span></h3>
            <div class="pin-list" role="list" @keydown="rowKeys">
              <div
                v-for="client in group.items"
                :key="client.uuid"
                class="m-item m-split-item pin-row"
                :data-row="client.name"
                :class="{ 'pin-row--stopped': client.enabled === false }"
                role="listitem"
                @contextmenu="onRowMenu($event, client)"
              >
                <div class="m-split-item__main pin-row__main">
                  <span class="m-item__lead"><span class="m-lead-circle m-shaped" :class="[leadTone(client), `m-shaped--${shapeFor(client)}`]"><MIcon :name="deviceIconFor(client.name, client.os)" /></span></span>
                  <span class="m-item__body">
                    <span class="m-item__title" data-redact="client">{{ client.name || $t('pin.unknown_client') }}</span>
                    <span v-if="rowText(client)" class="m-item__text" :class="{ 'pin-row__live': stateOf(client) === 'streaming' }">{{ rowText(client) }}</span>
                    <span v-if="client.remoteAccess" class="m-item__text">{{ remoteAccessText(client) }}</span>
                  </span>
                </div>
                <!-- a stopped device says so on its row and is restored from it, with no question -->
                <span v-if="client.enabled === false" class="pin-row__stopped"><span class="pin-badge"><MIcon name="block" />{{ $t('connections.stopped') }}</span><MButton variant="tonal" size="sm" icon="undo" :disabled="updating.has(client.uuid) || loading || saving" @click="restoreClient(client)">{{ $t('connections.restore') }}</MButton></span>
                <!-- cancel pairing: a red icon button, always in view, two steps before anything happens -->
                <button type="button" class="pin-row__unpair" :disabled="updating.has(client.uuid) || loading || saving" :aria-label="$t('connections.unpair_named', { name: client.name })" :data-tip="$t('connections.unpair_named', { name: client.name })" @click="requestUnpair(client)"><MIcon name="link_off" /></button>
                <i class="m-split-item__divider" aria-hidden="true" />
                <button type="button" class="m-split-item__gear" :disabled="updating.has(client.uuid)" :aria-label="$t('connections.settings_for', { name: client.name })" :data-tip="$t('connections.device_settings')" @click="editClient(client)"><MIcon name="settings" /></button>
              </div>
            </div>
          </section>
        </template>
      </MSection>

      <MGroup class="pin-net">
        <MItem href="/config#bind_address" icon="router" :title="$t('connections.network_question')" :text="$t('connections.network_hint')" />
      </MGroup>

      <MSection :title="$t('connections.danger_zone')">
        <MGroup>
          <MItem icon="delete" :title="$t('troubleshooting.unpair_all')">
            <template #trail>
              <MButton variant="danger" size="sm" :disabled="actionBusy || !clients.length" @click="confirmAction = { type: 'unpair-all' }">{{ $t('troubleshooting.unpair_all') }}</MButton>
            </template>
          </MItem>
        </MGroup>
      </MSection>
    </MPage>

    <!-- Pairing: PIN pad or QR code -->
    <MSheet :persistent="pairingBusy" :model-value="showPairing" :title="$t('connections.add')" side="end" :close-label="$t('_common.close')" @update:model-value="(open) => !open && closePairing()">
      <div ref="pairForm" class="pin-pair" @keydown.capture="navigatePin">
        <MSeg block :disabled="pairingBusy" :model-value="pairMode" :label="$t('connections.pair_method')" :options="[{ value: 'pin', label: $t('pin.or_manual_pin'), icon: 'dialpad' }, { value: 'qr', label: $t('pin.qr_pairing'), icon: 'qr_code_2' }]" @update:model-value="setPairMode" />

        <div v-show="pairMode === 'pin'" id="pair-pin-panel" role="tabpanel" class="pin-pair__pin" tabindex="-1" autofocus @focus.self="focusPinStart">
          <RemoteInviteNotice v-if="showPairing && !inviteImage" :pin="pin" />
          <div v-if="canInvite || inviteImage" class="pin-pair__qr">
            <template v-if="inviteImage">
              <img :srcset="inviteImage + ' 2x'" style="max-width: min(100%, 340px); height: auto" :alt="$t('connections.remote_invite')" data-redact="pin" />
              <p class="pin-pair__hint">{{ $t('pin.qr_expires_in', { seconds: inviteSeconds }) }}</p>
              <MBanner tone="warn">{{ $t('connections.remote_invite_help') }}</MBanner>
              <MButton v-for="client in inviteApprovals" :key="client.uuid" class="pin-approval" variant="tonal" icon="verified_user" data-redact="client" @click="requestRemoteApproval(client)">
                <span>
                  {{ $t('connections.remote_enrollment_title', { name: client.name || $t('pin.unknown_client') }) }}
                  <bdi>{{ pairingSource(client.remoteEnrollment.source, t) }}</bdi>
                  <bdi data-redact="pin">{{ client.remoteEnrollment.code }}</bdi>
                </span>
              </MButton>
              <div>
                <MButton variant="tonal" icon="content_copy" @click="copyInvite">{{ $t('shell.copy_link') }}</MButton>
                <MButton variant="text" :disabled="pairingBusy" @click="clearInvite()">{{ $t('_common.cancel') }}</MButton>
              </div>
            </template>
            <MButton v-else variant="tonal" icon="qr_code_2" :loading="inviteLoading" :disabled="pairingBusy || cancellingInvite" @click="generateInvite">{{ $t('connections.remote_invite') }}</MButton>
          </div>
          <div v-if="!pinRequests.length || pairingBusy" class="pin-pair__wait"><MScallop :busy="pairingBusy" :label="$t('connections.waiting_client')"><MIcon name="dialpad" /></MScallop><span>{{ pairingBusy ? $t('connections.pairing') : $t('connections.waiting_client') }}</span></div>
          <p class="pin-pair__hint">{{ $t(needsPinChoice ? 'connections.pin_choose_device' : 'connections.pin_help') }}</p>
          <div v-if="pinRequests.length > 1 || needsPinChoice" class="pin-pair__requests" role="group" :aria-label="$t('pin.device_name')" data-redact="client">
            <MButton v-for="request in pinRequests" :key="request.id" :disabled="pairingBusy" :selected="selectedRequest?.id === request.id" variant="tonal" @click="chooseRequest(request)">
              {{ request.device_name }} · {{ request.id.slice(0, 6) }} · {{ pairingSource(request.source, t) }}
            </MButton>
          </div>
          <p v-if="selectedRequest" class="pin-pair__hint" data-redact="client"><bdi>{{ pairingSource(selectedRequest.source, t) }}</bdi></p>
          <div class="pin-pair__name" data-redact="client">
            <MField v-model="pairingDeviceName" :label="$t('pin.device_name')" :disabled="pairingBusy || !selectedRequest" @keydown.enter.prevent="submitPairing" />
          </div>
          <MPinPad v-if="pinActive && !confirmAction" data-redact="pin" @complete="focusPairSubmit" v-model="pinValue" :length="PIN_LENGTH" label="PIN" :backspace-label="$t('pin.delete_digit')" :disabled="pairingBusy || !selectedRequest" />
          <p v-if="clientError" class="pin-pair__error" role="alert">{{ clientError }}</p>
        </div>

        <div v-show="pairMode === 'qr'" id="pair-qr-panel" role="tabpanel" class="pin-pair__qr">
          <template v-if="qrActive">
            <img :src="qrDataUrl" class="pair-qr-image" alt="QR Code" data-redact="pin" />
            <p class="pin-pair__qrpin" data-redact="pin">PIN <b>{{ qrPin }}</b></p>
            <p class="pin-pair__hint">{{ $t('pin.qr_expires_in', { seconds: qrRemaining }) }}</p>
          </template>
          <p v-if="qrError" class="pin-pair__error" role="alert">{{ qrError }}</p>
          <MButton variant="tonal" icon="qr_code_2" :disabled="qrLoading" @click="generateQrCode">{{ $t(qrActive ? 'pin.qr_refresh' : 'pin.qr_generate') }}</MButton>
          <MBanner tone="warn">{{ $t('pin.qr_pairing_warning') }}</MBanner>
        </div>
      </div>
      <template v-if="pairMode === 'pin'" #actions>
        <MButton class="pin-pill" icon="check" @keydown.up.prevent="focusPad" :loading="pairingBusy" :disabled="!pairReady" @click="submitPairing">{{ $t('pin.send') }}</MButton>
      </template>
    </MSheet>

    <MSheet :model-value="remoteManagementOpen" :title="$t('connections.remote_access_title')" side="end" :close-label="$t('_common.close')" @update:model-value="(open) => !open && closeRemoteManagement()">
      <div class="pin-remote-management">
        <MBanner v-if="!remoteConnectLoaded && !loading && !nodeDraftConflict" tone="warn">{{ $t('connections.remote_access_unavailable') }}</MBanner>
        <MBanner v-if="remoteConnectMessage && remoteConnectLoaded" :tone="remoteConnectMessageTone">{{ remoteConnectMessage }}</MBanner>
        <MSection :title="$t('connections.remote_access_title')">
          <MGroup>
            <MSwitchItem
              :model-value="remoteConnect.enabled"
              :title="$t('connections.remote_access_enable')"
              :info="$t(remoteSwitchInfo)"
              :disabled="remoteSwitchDisabled"
              @update:model-value="setRemoteConnectEnabled"
            />
          </MGroup>
          <MFooter v-if="remoteConnectStatus">{{ remoteConnectStatus }}</MFooter>
        </MSection>
        <MSection :title="$t('connections.remote_custom_title')">
          <template #action>
            <MButton variant="tonal" size="sm" icon="add" :disabled="loading || !remoteConnectLoaded || remoteConnectSaving || editingNodeKey !== null || nodeDraft.length >= MAX_SAVED_NODES" @click="openAddNode">
              {{ $t('connections.remote_custom_add_nodes') }}
            </MButton>
          </template>
          <MEmpty v-if="!nodeDraft.length" icon="dns" :title="$t('connections.remote_status_not_configured')" />
          <div v-else class="pin-peer-list">
            <div v-for="(node, index) in nodeDraft" :key="node.key" class="pin-peer-row">
              <div class="pin-peer-row__body">
                <span class="pin-peer-row__title">{{ index + 1 }} · {{ $t(boundIndex(node.peer) === 0 ? 'connections.remote_custom_primary' : boundIndex(node.peer) > 0 ? 'connections.remote_custom_backup' : 'connections.remote_custom_unbound') }}</span>
                <template v-if="editingNodeKey === node.key">
                  <MField v-model="editingNodeName" :label="$t('connections.remote_custom_name_optional')" :placeholder="$t('connections.remote_custom_name_placeholder')" :error="editingNodeNameError" :disabled="remoteConnectSaving" />
                  <MField v-model="editingNodeAddress" :label="$t('connections.remote_custom_url')" :placeholder="$t('connections.remote_custom_placeholder')" :error="editingNodeError" :disabled="remoteConnectSaving" />
                </template>
                <div v-else class="pin-peer-row__address-block">
                  <span class="pin-peer-row__name">{{ node.name || node.peer }}</span>
                  <span v-if="node.name" class="pin-peer-row__address">{{ node.peer }}</span>
                </div>
              </div>
              <div class="pin-peer-row__actions">
                <template v-if="editingNodeKey === node.key">
                  <MButton variant="text" size="sm" :disabled="remoteConnectSaving" @click="cancelEditNode">{{ $t('_common.cancel') }}</MButton>
                  <MButton variant="tonal" size="sm" :disabled="!!editingNodeError || !!editingNodeNameError || remoteConnectSaving" @click="saveEditedNode">{{ $t('_common.save') }}</MButton>
                </template>
                <template v-else>
                  <MButton v-if="boundIndex(node.peer) > 0" variant="text" size="sm" icon="flag" :aria-label="$t('connections.remote_custom_make_primary')" :disabled="remoteConnectSaving || editingNodeKey !== null" @click="makePrimary(node.key)">{{ $t('connections.remote_custom_make_primary') }}</MButton>
                  <MButton v-if="nodeDraft.length > 0" variant="tonal" size="sm" :selected="isBound(node.peer)" :disabled="remoteConnectSaving || editingNodeKey !== null || (!isBound(node.peer) && boundPeersDraft.length >= 3)" @update:selected="(selected) => selected ? bindNode(node.key) : unbindNode(node.key)">{{ $t(isBound(node.peer) ? 'connections.remote_custom_unbind' : 'connections.remote_custom_bind') }}</MButton>
                  <MButton variant="text" size="sm" icon="edit" :disabled="remoteConnectSaving || editingNodeKey !== null" :aria-label="$t('connections.remote_custom_edit_node', { id: index + 1 })" @click="editNode(node)">{{ $t('connections.remote_custom_edit') }}</MButton>
                  <MButton variant="text" size="sm" icon="delete" :disabled="remoteConnectSaving || editingNodeKey !== null" :aria-label="$t('connections.remote_custom_remove_node', { id: index + 1 })" @click="removeNode(node.key)">{{ $t('connections.remote_custom_remove') }}</MButton>
                </template>
              </div>
            </div>
          </div>
          <MFooter>{{ $t('connections.remote_custom_bound_count', { count: boundPeersDraft.length }) }}</MFooter>
          <MBanner v-if="stopBlocked" tone="warn">{{ $t('connections.remote_access_switch_override') }}</MBanner>
          <MBanner v-if="!nodeDraftConflict && boundPeersDirty && remoteConnect.enabled && boundPeersDraft.length" tone="warn">{{ $t('connections.remote_custom_apply_warning') }}</MBanner>
          <MFooter v-if="remoteConnect.customPeers?.length">{{ $t('connections.remote_custom_sync_note') }}</MFooter>
          <div v-if="nodeDraftDirty && !nodeDraftConflict" class="pin-peer-list__footer">
            <MButton variant="text" :disabled="remoteConnectSaving || !remoteConnectLoaded" @click="discardNodeDraft">{{ $t('connections.remote_custom_discard') }}</MButton>
            <MButton variant="filled" :loading="remoteConnectSaving" :disabled="!nodeDraftCanSave" @click="saveNodeDraft">
              {{ $t(remoteConnect.enabled && boundPeersDirty ? 'connections.remote_custom_save_apply' : 'connections.remote_custom_save_draft') }}
            </MButton>
          </div>
        </MSection>
      </div>
      <template v-if="nodeDraftConflict" #actions>
        <MBanner tone="warn">
          {{ $t('connections.remote_custom_conflict') }}
          <template #actions>
            <MButton v-if="!remoteConnectLoaded" variant="text" :loading="loading" :disabled="remoteConnectSaving || loading" @click="refreshClients()">{{ $t('shell.pane_reload') }}</MButton>
            <MButton v-else variant="text" :disabled="remoteConnectSaving" @click="discardNodeDraft">{{ $t('connections.remote_custom_discard') }}</MButton>
          </template>
        </MBanner>
      </template>
    </MSheet>

    <MSheet :model-value="addNodeOpen" :title="$t('connections.remote_custom_add_nodes')" side="end" :close-label="$t('_common.close')" @update:model-value="(open) => !open && closeAddNode()">
      <div class="pin-custom-peer-editor">
        <MBanner tone="info" icon="verified_user"><strong>{{ $t('connections.remote_custom_technology') }}</strong><br>{{ $t('connections.remote_custom_secure_mode_required') }}</MBanner>
        <MBanner v-if="nodeDraftConflict" tone="warn">{{ $t('connections.remote_custom_conflict') }}</MBanner>
        <MBanner v-if="remoteConnectMessage" :tone="remoteConnectMessageTone">{{ remoteConnectMessage }}</MBanner>
        <MField v-model="newNodeName" :label="$t('connections.remote_custom_name_optional')" :placeholder="$t('connections.remote_custom_name_placeholder')" :supporting="$t('connections.remote_custom_name_help')" :error="newNodeNameError" :disabled="remoteConnectSaving" />
        <MField v-model="newNodeAddress" :label="$t('connections.remote_custom_url')" :placeholder="$t('connections.remote_custom_placeholder')" :supporting="$t('connections.remote_custom_address_help')" :error="newNodeError" :disabled="remoteConnectSaving" />
        <div class="pin-custom-peer-editor__actions">
          <MButton variant="text" icon="add" :disabled="remoteConnectSaving || nodeDraft.length >= MAX_SAVED_NODES" @click="openBatchNodes">{{ $t('connections.remote_custom_add_multiple') }}</MButton>
        </div>
        <MFooter>{{ $t('connections.remote_custom_catalogue_limit', { count: MAX_SAVED_NODES }) }}</MFooter>
      </div>
      <template #actions>
        <MButton variant="text" :disabled="remoteConnectSaving" @click="closeAddNode">{{ $t('_common.cancel') }}</MButton>
        <MButton class="pin-pill" :disabled="!!newNodeError || !!newNodeNameError || remoteConnectSaving || nodeDraft.length >= MAX_SAVED_NODES" @click="addSingleNode">{{ $t('connections.remote_custom_add_to_list') }}</MButton>
      </template>
    </MSheet>

    <MSheet :model-value="batchNodesOpen" :title="$t('connections.remote_custom_add_multiple')" side="end" :close-label="$t('_common.close')" @update:model-value="(open) => !open && closeBatchNodes()">
      <div class="pin-custom-peer-editor">
        <MBanner v-if="nodeDraftConflict" tone="warn">{{ $t('connections.remote_custom_conflict') }}</MBanner>
        <MBanner v-if="remoteConnectMessage" :tone="remoteConnectMessageTone">{{ remoteConnectMessage }}</MBanner>
        <MFooter>{{ $t('connections.remote_custom_batch_help', { count: Math.max(0, MAX_SAVED_NODES - nodeDraft.length) }) }}</MFooter>
        <MField v-model="batchNodeInput" type="textarea" :rows="5" :label="$t('connections.remote_custom_batch_input')" :disabled="remoteConnectSaving" />
        <div class="pin-custom-peer-editor__actions">
          <MButton variant="filled" icon="search" :disabled="remoteConnectSaving" @click="parseBatchNodes">{{ $t('connections.remote_custom_identify') }}</MButton>
        </div>
        <div v-if="batchCandidates.length" class="pin-batch-candidates">
          <label v-for="candidate in batchCandidates" :key="candidate.key" class="pin-batch-candidate" :class="{ 'pin-batch-candidate--invalid': !candidate.peer || candidate.duplicate }">
            <input v-model="candidate.selected" type="checkbox" :disabled="!candidate.peer || candidate.duplicate || (!candidate.selected && batchSelectedCount >= MAX_SAVED_NODES - nodeDraft.length)" />
            <span><strong>{{ candidate.peer || candidate.raw }}</strong><small>{{ candidate.duplicate ? $t('connections.remote_custom_duplicate') : !candidate.peer ? $t('connections.remote_custom_invalid_line') : candidate.raw !== candidate.peer ? $t('connections.remote_custom_normalized') : '' }}</small></span>
          </label>
        </div>
        <MFooter v-if="batchCandidates.length">{{ $t('connections.remote_custom_batch_limit', { count: Math.max(0, MAX_SAVED_NODES - nodeDraft.length) }) }}</MFooter>
      </div>
      <template #actions>
        <MButton variant="text" :disabled="remoteConnectSaving" @click="closeBatchNodes">{{ $t('_common.cancel') }}</MButton>
        <MButton class="pin-pill" :disabled="!batchSelectedCount || remoteConnectSaving" @click="addBatchNodes">{{ $t('connections.remote_custom_add_selected', { count: batchSelectedCount }) }}</MButton>
      </template>
    </MSheet>

    <ConfirmDialog :show="clearNodesConfirm" dialog-id="clear-remote-nodes" :title="$t('connections.remote_custom_clear_title')" title-icon="warning" tone="danger" :close-label="$t('_common.close')" @close="clearNodesConfirm = false">
      <p>{{ $t('connections.remote_custom_clear_warning') }}</p>
      <template #actions>
        <MButton variant="text" @click="clearNodesConfirm = false">{{ $t('_common.cancel') }}</MButton>
        <MButton variant="danger" :loading="remoteConnectSaving" :disabled="!nodeDraftCanSave" @click="confirmSaveNodeDraft">{{ $t('connections.remote_custom_clear_confirm') }}</MButton>
      </template>
    </ConfirmDialog>

    <!-- Device settings: side sheet on wide windows, bottom sheet on narrow ones -->
    <MSheet :model-value="!!selectedClient" :title="$t('connections.device_settings')" side="end" :close-label="$t('_common.close')" @update:model-value="(open) => !open && !saving && closeDevice()">
      <div v-if="selectedClient" class="pin-device">
        <div class="pin-device__head">
          <span class="m-lead-circle" :class="leadTone(selectedClient)"><MIcon :name="deviceIconFor(selectedClient.name, selectedClient.os)" /></span>
          <MField data-redact="client" v-model="selectedClient.name" :label="$t('pin.device_name')" />
        </div>

        <MBanner v-if="remoteConnectMessage" :tone="remoteConnectMessageTone">{{ remoteConnectMessage }}</MBanner>

        <MSection v-if="selectedClient.remoteAccess" :title="$t('connections.remote_access_title')">
          <MGroup>
            <MSwitchItem
              :model-value="selectedClient.remoteAccess.enabled"
              :title="$t('connections.remote_device_enabled')"
              :info="$t('connections.remote_device_pause_help')"
              :disabled="updating.has(selectedClient.uuid) || remoteConnectSaving"
              @update:model-value="(enabled) => setRemoteAccessEnabled(selectedClient.uuid, enabled)"
            />
          </MGroup>
        </MSection>

        <MBanner v-if="selectedClient.enabled === false" tone="warn" icon="block" class="pin-device__stopped">
          {{ $t('connections.sheet_stopped') }}
          <template #actions><MButton variant="tonal" size="sm" icon="undo" :disabled="updating.has(selectedClient.uuid)" @click="restoreClient(selectedClient)">{{ $t('connections.restore') }}</MButton></template>
        </MBanner>

        <MSection :title="$t('connections.display_settings')">
          <MGroup>
            <MChoiceItem v-model="selectedClient.hdrBrightnessMode" :title="$t('pin.hdr_brightness')" :cancel-label="$t('_common.cancel')" :options="[{ value: 'auto', label: $t('pin.hdr_brightness_auto') }, { value: 'manual', label: $t('pin.hdr_brightness_manual') }]" />
            <MFieldItem
              v-for="field in (selectedClient.hdrBrightnessMode === 'manual' ? brightnessFields : [])"
              :key="field.key"
              v-model="selectedClient[field.key]"
              type="number"
              :label="$t(field.label)"
              :min="field.min"
              :max="field.max"
              :step="field.step"
              :error="brightnessErrors(selectedClient, brightnessFields).includes(field.key) ? `${field.min} – ${field.max}` : ''"
            />
            <MChoiceItem v-model="selectedClient.hdrProfile" :title="$t('pin.color_profile_override')" :cancel-label="$t('_common.cancel')" :disabled="!hasIccFileList" :options="profileOptions" />
            <MChoiceItem v-model="selectedClient.deviceSize" :title="$t('pin.device_size')" :cancel-label="$t('_common.cancel')" :options="sizeOptions" />
          </MGroup>
          <MFooter v-if="selectedClient.hdrBrightnessRuntime?.active">{{ $t('connections.current_brightness') }} {{ formatHdrNits(selectedClient.hdrBrightnessRuntime.maxNits) }} nits</MFooter>
          <MFooter>{{ $t('connections.display_hint') }}</MFooter>
        </MSection>

        <!-- the danger zone at the foot of the sheet: a labelled list, red icon and red title, the whole row is the button; each action asks again -->
        <section class="pin-danger" :aria-label="$t('connections.danger_zone')">
          <h3 class="pin-danger__label">{{ $t('connections.danger_zone') }}</h3>
          <MGroup>
            <MItem v-if="selectedClient.enabled !== false" action class="pin-danger__item" icon="block" :title="$t('connections.disable_row')" :text="$t('connections.disable_row_text')" @click="requestDisable(selectedClient)"><template #trail><MIcon name="chevron_right" /></template></MItem>
            <MItem action class="pin-danger__item" icon="link_off" :title="$t('connections.unpair')" :text="$t('connections.unpair_row_text')" @click="requestUnpair(selectedClient)"><template #trail><MIcon name="chevron_right" /></template></MItem>
          </MGroup>
        </section>
        <MFooter>ID · {{ selectedClient.uuid }}</MFooter>
        <p v-if="clientError" class="pin-pair__error" role="alert">{{ clientError }}</p>
      </div>
      <template #actions>
        <MButton variant="text" :disabled="saving" @click="closeDevice">{{ $t('_common.cancel') }}</MButton>
        <MButton class="pin-pill" :loading="saving" :disabled="!canSaveDevice(selectedClient, brightnessFields)" @click="saveDevice">{{ $t('_common.save') }}</MButton>
      </template>
    </MSheet>

    <ConfirmDialog
      :show="!!confirmAction"
      dialog-id="client-action"
      :title="confirmationTitle"
      :title-icon="isUndo ? 'check_circle' : isRemoteApproval ? 'verified_user' : 'warning'"
      :tone="isRemoteApproval ? 'info' : 'danger'"
      :dismissible="!actionBusy"
      :close-label="$t('_common.close')"
      @close="confirmAction = null"
    >
      <p v-if="isRemoteApproval" data-redact="client"><bdi>{{ pairingSource(confirmAction.client.remoteEnrollment.source, t) }}</bdi></p>
      <p v-if="isUndo" data-redact="pin"><bdi>{{ confirmAction.client.remoteEnrollment.code }}</bdi></p>
      <p ref="confirmationText" :data-redact="isRemoteApproval ? 'pin' : undefined">{{ confirmationBody }}</p>
      <p v-if="isUndo" class="pin-confirm__how"><MIcon name="undo" />{{ $t('connections.remote_enrollment_undo_help') }}</p>
      <p v-if="confirmAction?.type === 'disable'" class="pin-confirm__how"><MIcon name="undo" />{{ $t('connections.disable_how') }}</p>
      <p v-if="clientError" class="pin-pair__error" role="alert">{{ clientError }}</p>
      <template #actions>
        <div v-if="isRemoteApproval" class="pin-confirm__actions">
          <MButton :key="confirmAction.type" variant="outlined" :class="{ 'pin-confirm__undo': isUndo }" :icon="isUndo ? 'undo' : 'verified_user'"
            :loading="actionBusy" :disabled="actionBusy || undoGuard" @keydown.right.prevent="$event.currentTarget.nextElementSibling?.focus()" @click="performAction">
            {{ $t(isUndo ? 'connections.remote_enrollment_undo' : 'connections.remote_enrollment_approve') }}
          </MButton>
          <MButton ref="safeAction" autofocus variant="filled" :disabled="actionBusy" @keydown.left.prevent="$event.currentTarget.previousElementSibling?.focus()" @click="confirmAction = null">
            {{ $t(isUndo ? '_common.close' : '_common.cancel') }}
          </MButton>
        </div>
        <template v-else>
          <MButton variant="text" :disabled="actionBusy" @keydown.right.prevent="$event.currentTarget.nextElementSibling?.focus()" @click="confirmAction = null">{{ $t('_common.cancel') }}</MButton>
          <MButton variant="danger" :disabled="actionBusy" @keydown.left.prevent="$event.currentTarget.previousElementSibling?.focus()" @click="performAction">{{ confirmButtonLabel }}</MButton>
        </template>
      </template>
    </ConfirmDialog>
    <MSnackbar v-model="noticeOpen" :message="notice" />
  </div>
</template>

<script setup>
import { computed, inject, nextTick, onMounted, onUnmounted, ref, watch } from 'vue'
import { useI18n } from 'vue-i18n'
import { MBanner, MButton, MChoiceItem, MEmpty, MField, MFieldItem, MFooter, MGroup, MIcon, MItem, MPage, MPinPad, MPromo, MScallop, MSection, MSeg, MSheet, MSkeleton, MSnackbar, MSwitchItem, usePageFilter, contextTexts } from 'foundation-ui/vue'
import ConfirmDialog from '../components/common/ConfirmDialog.vue'
import { formatHdrNits, usePin } from '../composables/usePin.js'
import { usePendingPin } from '../composables/usePendingPin.js'
import { navigatePin, watchPairingPad } from '../utils/pinNavigation.js'
import { useRemoteInvite } from '../composables/useRemoteInvite.js'
import RemoteInviteNotice from '../components/RemoteInviteNotice.vue'
import { useQrPair } from '../composables/useQrPair.js'
import { MAX_SAVED_NODES, useRemotePeerDraft } from '../composables/useRemotePeerDraft.js'
import { deviceIconFor } from '../utils/homeData.js'
import { clientTexts, filterClients, groupClients, kindOptions } from '../utils/clientList.js'
import { PIN_LENGTH, approvalsForInvite, brightnessErrors, canSaveDevice, canSubmitPairing, clientState, pairingSource } from '../utils/pairing.js'

const { t, locale } = useI18n()
const webShell = inject('webShell', null)
const pin = usePin(t)
const {
  pairingDeviceName, cancellingInvite, clients, clientsAt, hdrProfileList, hasIccFileList, loading, saving, updating, clientError, listError,
    remoteConnect, remoteConnectLoaded, remoteConnectSaving, remoteConnectMessage, remoteConnectMessageTone, remoteSwitchDisabled, remoteSwitchInfo,
    refreshClients: loadClients, setRemoteConnectEnabled, setRemoteAccessEnabled,
  unpairAll, unpairSingle, saveClient, startEdit, cancelEdit, setClientEnabled, approveRemoteEnrollment, undoRemoteEnrollment, pairClient, loadConfig, loadColorProfiles,
} = pin
// the page opens on the list skeleton and stays on it until the first list has come back (before that `loading` is still false and the empty state would show for a moment)
const listed = ref(false)
const { qrDataUrl, qrPin, qrRemaining, qrLoading, qrError, qrPaired, qrActive, generateQrCode, cancelQrCode } = useQrPair()

const tx = computed(() => clientTexts(locale.value))
const {
  remoteManagementOpen, openRemoteManagement, closeRemoteManagement,
  nodeDraft, boundPeersDraft, boundPeersDirty, nodeDraftDirty, nodeDraftConflict, nodeDraftCanSave,
  boundIndex, isBound, bindNode, unbindNode, makePrimary, removeNode,
  editingNodeKey, editingNodeAddress, editingNodeName, editingNodeError, editingNodeNameError,
  editNode, cancelEditNode, saveEditedNode,
  addNodeOpen, newNodeAddress, newNodeName, newNodeError, newNodeNameError,
  openAddNode, closeAddNode, addSingleNode,
  batchNodesOpen, batchNodeInput, batchCandidates, batchSelectedCount,
  openBatchNodes, closeBatchNodes, parseBatchNodes, addBatchNodes,
  clearNodesConfirm, stopBlocked, discardNodeDraft, saveNodeDraft, confirmSaveNodeDraft,
} = useRemotePeerDraft(pin, t, () => say(t('connections.remote_custom_saved')))
const remoteConnectStatus = computed(() => {
  if (!remoteConnectLoaded.value) return t(loading.value ? 'pin.loading' : 'connections.remote_access_unavailable')
  if (!remoteConnect.value.enabled && (remoteConnect.value.applyPending || remoteConnect.value.running)) {
    return t('connections.remote_service_stopping')
  }
  if (!remoteConnect.value.runtimeStateKnown) {
    return ''
  }
  if (remoteConnect.value.applyPending) {
    return t('connections.remote_service_applying')
  }
  if (!remoteConnect.value.enabled) return ''
  return remoteConnect.value.running ? t('connections.remote_status_process_running') : t('connections.remote_access_starting')
})
const remoteConnectSummary = computed(() => {
  if (!remoteConnectLoaded.value) return t(loading.value ? 'pin.loading' : 'connections.remote_access_unavailable')
  if (remoteConnect.value.peerOverridden) return remoteConnectStatus.value || t('connections.remote_access_peer_override')
  const savedCount = remoteConnect.value.savedPeers?.length || remoteConnect.value.customPeers?.length || 0
  if (!savedCount) {
    return remoteConnectStatus.value || t('connections.remote_status_not_configured')
  }
  const nodes = t('connections.remote_custom_bound_summary', { count: remoteConnect.value.customPeers?.length || 0 })
  return remoteConnectStatus.value ? remoteConnectStatus.value + ' · ' + nodes : nodes
})
const openRemotePage = () => window.location.assign('/remote-connect')
// 30 clients are not one column: grouped by the kind of device, filtered by kind and by name
const kind = ref('all')
const query = ref('')
// a client chosen in the search: the filter takes its name, the row pulses
usePageFilter({ page: 'pin', apply: (q) => { kind.value = 'all'; query.value = q }, rowSelector: (q) => `[data-row="${CSS.escape(q)}"]` })
const kindChoices = computed(() => kindOptions(clients.value, tx.value))
const shown = computed(() => filterClients(clients.value, kind.value, query.value))
const groups = computed(() => groupClients(shown.value))
// the devices that cannot connect are one group under their own heading, below the others
const listGroups = computed(() => {
  const on = groupClients(shown.value.filter((c) => c.enabled !== false))
  const off = shown.value.filter((c) => c.enabled === false)
  return off.length ? [...on, { kind: '__stopped', items: off }] : on
})
watch(kindChoices, (options) => { if (!options.some((o) => o.value === kind.value)) kind.value = 'all' })

const showPairing = ref(false)
const pairMode = ref('pin')
const pinValue = ref('')
const pairingBusy = ref(false)
const pairForm = ref(null)
const confirmationText = ref(null)
const selectedUuid = ref(null)
const selectedClient = computed(() => clients.value.find((client) => client.uuid === selectedUuid.value))
const confirmAction = ref(null)
const actionBusy = ref(false)
const notice = ref('')
const noticeOpen = ref(false)
const say = (text) => { notice.value = text; noticeOpen.value = true }
let refreshTimer
let disposed = false

const stateOf = clientState
// The second line says something the switch does not: that the client is streaming now, or the device size when one was chosen (a medium, tablet size too); a client without a chosen size is treated as medium by the host, so every row would read the same.
const DEFAULT_DEVICE_SIZE = 'medium'
const rowText = (client) => (stateOf(client) === 'streaming' ? t('connections.streaming') : client.deviceSize && (client.deviceSizeSet || client.deviceSize !== DEFAULT_DEVICE_SIZE) ? `${t('pin.device_size')} · ${t(`pin.device_size_${client.deviceSize}`)}` : '')
const leadTone = (client) => ({ 'm-lead-circle--success': stateOf(client) === 'streaming', 'm-lead-circle--off': stateOf(client) === 'disabled' })
const remoteAccessText = (client) => {
  if (client.remoteAccess.pending || remoteConnect.value.applyPending) {
    return t('connections.remote_access_applying')
  }
  if (!client.remoteAccess.enabled) return t('connections.remote_access_paused')
  return t(remoteConnect.value.enabled ? 'connections.remote_access_allowed' : 'connections.remote_access_host_off')
}
const brightnessFields = [
  { key: 'hdrBrightnessMaxNits', label: 'pin.hdr_brightness_peak', min: 1, max: 10000, step: 1 },
  { key: 'hdrBrightnessMinNits', label: 'pin.hdr_brightness_min', min: 0, max: 100, step: 0.001 },
  { key: 'hdrBrightnessMaxFullFrameNits', label: 'pin.hdr_brightness_full_frame', min: 1, max: 10000, step: 1 },
]
const sizeOptions = computed(() => ['small', 'medium', 'large', 'huge'].map((size) => ({ value: size, label: t(`pin.device_size_${size}`) })))
const profileOptions = computed(() => {
  const current = selectedClient.value?.hdrProfile
  const list = [{ value: '', label: t('pin.system_color_profile') }]
  if (current && !hdrProfileList.value.includes(current)) list.push({ value: current, label: current })
  return list.concat(hdrProfileList.value.map((profile) => ({ value: profile, label: profile })))
})
const isUndo = computed(() => confirmAction.value?.type === 'remote-undo')
const isRemoteApproval = computed(() => isUndo.value || confirmAction.value?.type === 'remote-approval')
const safeAction = ref(null)
const undoGuard = ref(false)
watch(isUndo, (open, _, cleanup) => {
  undoGuard.value = open
  if (!open) return
  // The undo control replaces Allow. Ignore the second click of a double-click.
  const timer = setTimeout(() => { undoGuard.value = false }, 500)
  cleanup(() => clearTimeout(timer))
})
const confirmationTitle = computed(() => {
  if (isRemoteApproval.value) {
    const name = confirmAction.value.client.name || t('pin.unknown_client')
    return t(isUndo.value ? 'connections.remote_enrollment_granted' : 'connections.remote_enrollment_title', { name })
  }
  return confirmAction.value?.type === 'disable' ? t('connections.disable_title', { name: confirmAction.value.client?.name }) : confirmAction.value?.type === 'unpair-all' ? t('connections.unpair_all_title') : t('connections.unpair_title', { name: confirmAction.value?.client?.name })
})
const confirmationBody = computed(() => {
  if (isUndo.value) return t('connections.remote_enrollment_approved')
  if (confirmAction.value?.type === 'remote-approval') {
    return t('connections.remote_enrollment_body', { code: confirmAction.value.client.remoteEnrollment.code })
  }
  return t(confirmAction.value?.type === 'disable' ? 'connections.disable_body' : confirmAction.value?.type === 'unpair-all' ? 'connections.unpair_all_body' : 'connections.unpair_body', { n: clients.value.length })
})
const confirmButtonLabel = computed(() => {
  return confirmAction.value?.type === 'disable' ? t('connections.disable_action') : confirmAction.value?.type === 'unpair-all' ? t('troubleshooting.unpair_all') : t('connections.unpair')
})

// ---- Pairing ----
const canInvite = computed(() => remoteConnectLoaded.value && remoteConnect.value.canApproveEnrollment &&
  remoteConnect.value.enabled && remoteConnect.value.running && !remoteConnect.value.applyPending)
const { inviteId, image: inviteImage, remaining: inviteSeconds, loading: inviteLoading, generate: generateInvite,
  clear: clearInvite, copy: copyInvite } = useRemoteInvite(t, say, pin, id =>
    pairingBusy.value || (actionBusy.value && id && confirmAction.value?.client?.remoteEnrollment?.inviteId === id))
const pinActive = computed(() => showPairing.value && pairMode.value === 'pin' && !inviteLoading.value)
const { requests: pinRequests, selected: selectedRequest, choose: chooseRequest } =
  usePendingPin(pinActive, inviteId, pinValue, pairingDeviceName)
const needsPinChoice = computed(() => pinRequests.value.length > 0 && !selectedRequest.value)
const pairReady = computed(() => !!selectedRequest.value && canSubmitPairing(pinValue.value, pairingDeviceName.value))
const focusPad = () => pairForm.value?.querySelector(needsPinChoice.value ? '.pin-pair__requests .m-btn' : '.m-pin__key')?.focus()
watch([needsPinChoice, selectedRequest], ([picking, target], [wasPicking, previous]) => {
  if (!pinActive.value || pairingBusy.value || confirmAction.value) return
  if (picking !== wasPicking || (!previous && target && !inviteImage.value)) focusPad()
}, { flush: 'post' })
let focusInvite = false
const focusPinStart = () => {
  if (focusInvite) {
    focusInvite = false
    pairForm.value?.querySelector('.pin-pair__qr .m-btn')?.focus()
  } else focusPad()
}
const focusPairSubmit = async () => {
  await nextTick()
  if (pairReady.value) pairForm.value?.closest('dialog')?.querySelector('.pin-pill')?.focus()
}
// The sheet's first control is Close. Keep a numeric keyboard submission
// away from that button, including immediately after the invitation appears.
watch([pinActive, inviteImage], ([active, image], _, cleanup) => {
  if (!active) return
  // MSheet opens its native dialog on the next Vue tick.
  const frame = requestAnimationFrame(() => {
    const form = pairForm.value
    if (!form?.closest('dialog')?.open || form.contains(document.activeElement)) return
    if (image) form.querySelector('.pin-pair__qr .m-btn')?.focus({ preventScroll: true })
    else focusPinStart()
  })
  cleanup(() => cancelAnimationFrame(frame))
}, { flush: 'post' })
const openPairing = (mode = 'pin') => {
  clientError.value = ''
  pinValue.value = ''
  if (mode === 'qr') clearInvite()
  pairMode.value = mode === 'qr' ? 'qr' : 'pin'
  showPairing.value = true
  if (pairMode.value === 'qr' && !qrActive.value) void generateQrCode()
}
const closePairing = async () => {
  clearInvite()
  showPairing.value = false
  pinValue.value = ''
  if (qrActive.value) await cancelQrCode()
}
watch(() => showPairing.value || isRemoteApproval.value, (open, _, cleanup) => {
  if (open) cleanup(watchPairingPad(() => confirmAction.value ? confirmationText.value : pairForm.value, () => {
    if (pairingBusy.value || actionBusy.value) return
    if (confirmAction.value) confirmAction.value = null
    else void closePairing()
  }))
})
const setPairMode = async (mode) => {
  if (mode !== 'pin') clearInvite()
  if (mode === 'pin' && qrActive.value) await cancelQrCode()
  pairMode.value = mode
}
const submitPairing = async () => {
  if (!pairReady.value || pairingBusy.value) return
  pairingBusy.value = true
  try {
    if (await pairClient(pinValue.value, pairingDeviceName.value.trim(), selectedRequest.value.id)) {
      // Keep the temporary tunnel up for panel approval and credential delivery.
      clearInvite(false)
      await closePairing()
      say(t('connections.pair_sent'))
      await refreshClients()
    } else pinValue.value = ''
  } finally {
    pairingBusy.value = false
  }
}

// ---- Device settings ----
const editClient = (client) => {
  clientError.value = ''
  startEdit(client.uuid)
  selectedUuid.value = client.uuid
}
const closeDevice = () => {
  if (selectedUuid.value) cancelEdit(selectedUuid.value)
  selectedUuid.value = null
}
const saveDevice = async () => {
  if (!canSaveDevice(selectedClient.value, brightnessFields)) return
  selectedClient.value.name = selectedClient.value.name.trim()
  if (await saveClient(selectedUuid.value)) {
    selectedUuid.value = null
    say(t('connections.device_saved'))
  } else clientError.value ||= t('pin.save_failed')
}
// stopping a device is a ban: it always asks, and says what happens and how to undo it; restoring it is harmless and does not ask
const requestDisable = (client) => {
  closeDevice()
  clientError.value = ''
  confirmAction.value = { type: 'disable', client }
}
const restoreClient = async (client) => {
  clientError.value = ''
  if (await setClientEnabled(client.uuid, true)) say(t('connections.restored', { name: client.name }))
}
const pendingApprovals = computed(() => clients.value.filter(client => client.remoteEnrollment))
const inviteApprovals = computed(() => approvalsForInvite(pendingApprovals.value, inviteId.value))
const recentApprovals = computed(() => remoteConnect.value.canApproveEnrollment
  ? clients.value.filter(client => client.recentRemoteApproval) : [])
const showRecentApproval = client => {
  if (!remoteConnect.value.canApproveEnrollment || !client.recentRemoteApproval) return
  clientError.value = ''
  remoteApprovalUnavailable.value = false
  confirmAction.value = { type: 'remote-undo', client: { ...client, remoteEnrollment: client.recentRemoteApproval } }
}
const remoteApprovalUnavailable = ref(false)
const approvalParam = new URLSearchParams(window.location.search).get('remoteApproval')
const approvalRequestId = /^[a-f0-9]{64}$/.test(approvalParam || '') ? approvalParam : null
let approvalHandled = false

const refreshClients = async () => {
  const loaded = await loadClients()
  if (!disposed && loaded && approvalRequestId && !approvalHandled) {
    approvalHandled = true
    const client = pendingApprovals.value.find(item => item.remoteEnrollment.requestId === approvalRequestId)
    const approved = recentApprovals.value.find(item => item.recentRemoteApproval.requestId === approvalRequestId)
    if (client) requestRemoteApproval(client)
    else if (approved) showRecentApproval(approved)
    else if (remoteConnect.value.runtimeStateKnown) remoteApprovalUnavailable.value = true
    else approvalHandled = false
  }
  return loaded
}
const requestRemoteApproval = (client) => {
  if (!remoteConnect.value.canApproveEnrollment) return
  clientError.value = ''
  remoteApprovalUnavailable.value = false
  confirmAction.value = { type: 'remote-approval', client }
}
const requestUnpair = (client) => {
  closeDevice()
  clientError.value = ''
  confirmAction.value = { type: 'unpair', client }
}
const performAction = async () => {
  if (!confirmAction.value || actionBusy.value || undoGuard.value) return
  clientError.value = ''
  actionBusy.value = true
  try {
    const action = confirmAction.value
    let success = false
    if (action.type === 'disable') success = await setClientEnabled(action.client.uuid, false)
    else if (action.type === 'unpair') success = await unpairSingle(action.client.uuid)
    else if (action.type === 'remote-approval') {
      const result = await approveRemoteEnrollment(action.client.uuid, action.client.remoteEnrollment.requestId)
      if (result === false) {
        confirmAction.value = null
        remoteApprovalUnavailable.value = true
        return
      }
      if (result === true) {
        confirmAction.value = { type: 'remote-undo', client: action.client }
        if (inviteId.value && action.client.remoteEnrollment.inviteId === inviteId.value) {
          clearInvite(false)
          await closePairing()
        }
        return
      }
    } else if (action.type === 'remote-undo') {
      if (await undoRemoteEnrollment(action.client.uuid, action.client.remoteEnrollment.requestId)) {
        confirmAction.value = null
        say(t('connections.remote_enrollment_undone'))
      } else clientError.value = t('connections.remote_enrollment_undo_failed')
      return
    } else success = await unpairAll()
    if (success) {
      confirmAction.value = null
      say(action.type === 'disable' ? t('connections.stopped_note', { name: action.client?.name }) : t('connections.action_done'))
      if (!clients.value.length) openPairing()
    } else clientError.value ||= t('connections.action_failed')
  } finally {
    actionBusy.value = false
    if (isRemoteApproval.value) {
      await nextTick()
      safeAction.value?.$el?.focus()
    }
  }
}

// Right click on a client: settings, rename, allow or block, unpair
function onRowMenu(event, client) {
  if (!webShell?.showMenu) return
  const enabled = client.enabled !== false
  webShell.showMenu(event, [
    { id: 'settings', icon: 'settings', label: t('connections.device_settings') },
    { id: 'rename', icon: 'edit', label: t('pin.device_name') },
    { id: 'toggle', icon: enabled ? 'block' : 'undo', label: enabled ? t('connections.disable_row') : t('connections.restore') },
    ...(client.uuid ? [{ id: 'copy-id', icon: 'content_copy', label: contextTexts(String(locale.value)).copyDeviceId }] : []),
    { id: 'sep', divider: true },
    { id: 'unpair', icon: 'link_off', label: t('connections.unpair'), danger: true },
  ], client, (entry) => {
    if (entry.id === 'settings' || entry.id === 'rename') editClient(client)
    else if (entry.id === 'toggle') (enabled ? requestDisable(client) : restoreClient(client))
    else if (entry.id === 'copy-id') navigator.clipboard?.writeText(client.uuid).then(() => say(contextTexts(String(locale.value)).copied)).catch(() => {})
    else if (entry.id === 'unpair') requestUnpair(client)
  })
}
// Arrow keys move between rows on the same kind of control (switch to switch, gear to gear)
function rowKeys(event) {
  if (event.key !== 'ArrowDown' && event.key !== 'ArrowUp') return
  const kind = event.target.closest?.('.pin-row__unpair') ? '.pin-row__unpair' : event.target.closest?.('.m-split-item__gear') ? '.m-split-item__gear' : ''
  if (!kind) return
  const all = [...event.currentTarget.querySelectorAll(kind)]
  const next = all[all.indexOf(event.target.closest(kind)) + (event.key === 'ArrowDown' ? 1 : -1)]
  if (next) { next.focus(); event.preventDefault() }
}

// "Pair a client" of the list pane's action button
watch(() => webShell?.pending.value, (request) => {
  if (request !== 'pair' && request !== 'pair-qr') return
  webShell.pending.value = ''
  openPairing(request === 'pair-qr' ? 'qr' : 'pin')
}, { immediate: true })
watch(qrPaired, async (paired) => {
  if (paired) {
    await closePairing()
    await refreshClients()
    say(t('pin.qr_paired_success'))
  }
})
onMounted(async () => {
  await loadConfig()
  if (disposed) return
  const clientsLoaded = await refreshClients()
  if (disposed) return
  listed.value = true
  await loadColorProfiles()
  if (disposed) return
  if (!approvalRequestId) {
    if (window.location.hash === '#pairing-remote' && canInvite.value) {
      focusInvite = true
      openPairing()
    }
    else if (window.location.hash === '#pairing-qr') openPairing('qr')
    else if ((clientsLoaded && !clients.value.length) || window.location.hash === '#pairing') openPairing()
  }
  refreshTimer = setInterval(() => {
    if (!selectedUuid.value && (!showPairing.value || inviteImage.value || pin.activeInviteId.value) && !pairingBusy.value && !confirmAction.value && !loading.value && !remoteConnectSaving.value && !document.hidden && !updating.value.size) void refreshClients()
  }, 5000)
})
onUnmounted(() => {
  disposed = true
  clearInterval(refreshTimer)
})
const SHAPES = { mobile: 'cookie', tablet: 'clover', tv: 'sunny', laptop_mac: 'squircle', desktop_mac: 'squircle', desktop_windows: 'squircle', sports_esports: 'gem', view_in_ar: 'burst' }
const shapeFor = (client) => SHAPES[deviceIconFor(client.name, client.os)] || 'circle'
</script>
