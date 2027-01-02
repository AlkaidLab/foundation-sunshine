<script setup>
import { computed, ref, watch } from 'vue'
import { useI18n } from 'vue-i18n'
import { MButton, MDisplayCards, MExpander, MFooter, MGroup, MInfo, MItem, MModeCard, MPrepSeg, MSection, MSeg, MSnackbar, MSwitchItem, MValueDialog, displayTreeTexts, vddOn } from 'foundation-ui/vue'
import { vddPhysicalDisplays } from 'foundation-ui/settings/index.js'
import { $tp } from '../../../platform-i18n'
import CfgField from '../../../components/cfg/CfgField.vue'
import CfgSwitch from '../../../components/cfg/CfgSwitch.vue'
import { useVddSettings } from '../../../composables/useVddSettings.js'
import { prepChoices } from '../../../composables/displayPrep.js'
import { gdiNameOf, modeTargetOf, SCALES, useDisplayLive } from '../../../composables/useDisplayLive.js'
import { browsePath } from '../../../utils/browsePath.js'

// 显示器: the output display (cards like Windows' display settings, 自动 first), the display mode of the display that is streamed (three sliders, applied live by the control panel),
// how the physical displays are handled during a stream, and the headless switch. The physical display names and ids are in the 高级 expander.
const props = defineProps({ platform: { type: String, default: 'windows' }, config: { type: Object, required: true }, session: { type: Object, default: null }, focus: { type: String, default: '' } })
const { t, locale } = useI18n()
const x = computed(() => displayTreeTexts(locale.value))
const store = useVddSettings()
const windows = computed(() => props.platform === 'windows')

const VDD = 'ZakoHDR'
const physical = computed(() => (props.config.display_devices || []).filter((d) => !/FRIENDLY NAME:\s*Zako HDR/i.test(String(d?.data || ''))).map((d) => {
  const [info] = vddPhysicalDisplays({ display_devices: [d] })
  return { id: d.device_id, name: info?.name || String(d.device_id), gdi: gdiNameOf(d.data), primary: /DEVICE STATE:\s*PRIMARY/i.test(String(d.data || '')) }
}))
const chosen = computed({
  get: () => (props.config.output_name === VDD ? 'virtual' : props.config.output_name ? props.config.output_name : 'auto'),
  set: (id) => { props.config.output_name = id === 'virtual' ? VDD : id === 'auto' ? '' : id },
})
// The virtual display is the streamed target, but Windows applies its mode and scale through the physical display that is primary underneath it.
const modeTarget = computed(() => modeTargetOf(chosen.value, physical.value))
const target = computed(() => modeTarget.value?.gdi || '')
const live = useDisplayLive(() => target.value)
const { model: modeModel, resolutions: modeResolutions, refreshes: modeRefreshes, state: modeState, error: modeError } = live
live.load()
const streamed = computed(() => !!props.session)
const targetName = computed(() => modeTarget.value?.name || (chosen.value === 'auto' || chosen.value === 'virtual' ? x.value.display.auto : ''))
const sizeOf = (id) => (id === chosen.value && modeModel.value.resolution ? modeModel.value.resolution : '')
const cards = computed(() => [
  { id: 'auto', kind: 'auto', title: x.value.display.auto, text: x.value.display.autoText, size: sizeOf('auto') },
  ...(windows.value ? [{ id: 'virtual', kind: 'virtual', title: x.value.display.virtual, text: store.summary.value.active === null ? '' : store.summary.value.active ? x.value.display.virtualOn : x.value.display.virtualOff, size: sizeOf('virtual') }] : []),
  ...physical.value.map((d) => ({ id: d.id, kind: 'physical', title: d.name, text: d.gdi.replace(/^\\\\\.\\/, ''), primary: d.primary, size: sizeOf(d.id) })),
])

const prepOptions = computed(() => prepChoices({ windows: windows.value, virtual: chosen.value === 'virtual', current: props.config.display_device_prep }).map((value) => ({ value, label: x.value.prep[value] })))
const prepModel = computed({ get: () => props.config.display_device_prep || 'no_operation', set: (value) => { props.config.display_device_prep = value } })
const prepEffect = computed(() => x.value.prep.effect?.[prepModel.value] || '')
// 恢复机制说明挂在【显示器配置】标题旁的 info 图标上（MSection description），改动布局的策略才显示
const prepRestore = computed(() => (prepModel.value === 'no_operation' ? '' : t('config.prep_restore')))
// 息屏串流 (streaming with the physical screen off) needs the virtual display as the streamed output,
// 仅使用此显示器 as the layout and the whole-display capture; all three together are the ready state.
const exclusiveReady = computed(() => chosen.value === 'virtual' && prepModel.value === 'ensure_only_display' && (props.config.capture_target || 'display') === 'display')
const screenoffSnack = ref(false)
const privacyEnabled = computed(() => vddOn(props.config.vdd_privacy_screen))
const screenoffReady = computed(() => exclusiveReady.value && !privacyEnabled.value)
const posters = [
  ['privacy-screen/sunrise.jpg', 'vdd_privacy_sunrise'],
  ['privacy-screen/night-shift.jpg', 'vdd_privacy_night_shift'],
  ['privacy-screen/paper-plane.jpg', 'vdd_privacy_paper_plane'],
  ['privacy-screen/do-not-disturb/door-hanger.jpg', 'vdd_privacy_door_hanger'],
  ['privacy-screen/do-not-disturb/pixel-den.jpg', 'vdd_privacy_pixel_den'],
  ['privacy-screen/do-not-disturb/arcade-comic.jpg', 'vdd_privacy_arcade_comic'],
  ['privacy-screen/minimal/soft-gold.jpg', 'vdd_privacy_soft_gold'],
  ['privacy-screen/minimal/pine-mist.jpg', 'vdd_privacy_pine_mist'],
  ['privacy-screen/minimal/dawn-arc.jpg', 'vdd_privacy_dawn_arc'],
]
const posterPath = computed({
  get: () => props.config.vdd_privacy_image || posters[0][0],
  set: (value) => { props.config.vdd_privacy_image = value },
})
const selectedPreset = computed(() => posters.find(([path]) => path === posterPath.value))
const pathDialog = ref(false)
const browsePoster = browsePath('file', () => t('config.vdd_privacy_custom'))
const customPath = computed({
  get: () => selectedPreset.value ? '' : posterPath.value,
  set: (value) => { posterPath.value = value || posters[0][0] },
})
async function chooseHostImage() {
  if (browsePoster) {
    try {
      const path = await browsePoster()
      if (path && privacyEnabled.value) posterPath.value = path
      return
    } catch { /* The native picker is unavailable; allow entering a host path. */ }
  }
  pathDialog.value = true
}
// 捕获目标: an experimental choice parked in the page's 高级 expander; window capture needs Windows
// Graphics Capture, so the choice also selects the capture method.
const targets = computed(() => ['display', 'window'].map((value) => ({ value, label: t(`config.capture_target_${value}`) })))
const captureTarget = computed({ get: () => props.config.capture_target || 'display', set: (value) => { props.config.capture_target = value } })
watch(() => props.config.capture_target, (value) => { if (value === 'window' && props.config.capture !== 'wgc') props.config.capture = 'wgc' })
// one click applies the screen-off combination: it writes through the reactive setters (chosen/prepModel/
// captureTarget), so the change lands in the same unsaved-changes flow as a manual edit
const prepareExclusive = () => {
  chosen.value = 'virtual'
  prepModel.value = 'ensure_only_display'
  if ((props.config.capture_target || 'display') !== 'display') captureTarget.value = 'display'
  screenoffSnack.value = true
}
const applyScreenoff = () => {
  props.config.vdd_privacy_screen = 'disabled'
  prepareExclusive()
}

const headless = computed({ get: () => vddOn(props.config?.vdd_headless_create), set: (value) => store.set({ vdd_headless_create: value }) })
// 搜索定位到折叠区内的行（物理显示器列表、捕获目标、窗口标题）时，折叠区要一起展开
const open = ref(['display_devices', 'capture_target', 'window_title'].includes(props.focus))
</script>

<template>
  <MSection :title="x.sections.output.target">
    <template v-if="windows">
      <MDisplayCards v-model="chosen" data-cfg="output_name" :label="$t('config.output_name_windows')" :items="cards" :primary-label="x.display.primary" />
      <MFooter v-if="!physical.length">{{ x.display.noneFound }}</MFooter>
    </template>
    <MGroup v-else>
      <CfgField :config="config" k="output_name" label="config.output_name_unix" help="config.output_name_desc_unix" placeholder="0" />
    </MGroup>
  </MSection>

  <MSection v-if="windows" :title="x.sections.output.prep" :description="prepRestore">
    <MPrepSeg v-model="prepModel" data-cfg="display_device_prep" :label="$tp('config.display_device_prep')" :options="prepOptions" />
    <MFooter v-if="prepEffect && !(privacyEnabled && exclusiveReady)">{{ t('config.prep_effect_prefix', { effect: prepEffect }) }}</MFooter>
    <MGroup>
      <CfgSwitch :config="config" k="stop_on_last_video_session" :on="true" :off="false" def="false" icon="logout" />
      <CfgSwitch v-if="String(config?.stop_on_last_video_session ?? 'false') === 'true'" :config="config" k="stop_and_terminate_on_last_video_session" :on="true" :off="false" def="false" />
    </MGroup>
    <MGroup>
      <MItem icon="dark_mode" wrap :title="t('config.screenoff_card_title')" :text="privacyEnabled ? t('_common.disabled') : screenoffReady ? t('config.screenoff_status_ready') : t('config.screenoff_status_todo')">
        <template #trail>
          <MInfo :text="t('config.screenoff_tip')" />
          <MButton v-if="!screenoffReady" variant="tonal" size="s" @click="applyScreenoff">{{ t('config.screenoff_action') }}</MButton>
        </template>
      </MItem>
    </MGroup>
    <MGroup>
      <CfgSwitch :config="config" k="vdd_privacy_screen" def="disabled" icon="visibility_off" />
      <MItem v-if="privacyEnabled && !exclusiveReady" :title="t('config.vdd_privacy_setup')" :text="t('config.screenoff_status_todo')">
        <template #trail><MButton variant="tonal" size="s" @click="prepareExclusive">{{ t('config.screenoff_action') }}</MButton></template>
      </MItem>
      <MItem v-if="privacyEnabled" data-cfg="vdd_privacy_image" :title="$t('config.vdd_privacy_image')" :text="selectedPreset ? t('config.' + selectedPreset[1]) : customPath" wrap stack plain>
        <template #trail>
          <MButton variant="tonal" size="s" @click="chooseHostImage">{{ t('config.vdd_privacy_custom') }}</MButton>
        </template>
        <template #control>
          <fieldset class="privacy-posters" :aria-label="t('config.vdd_privacy_image')">
            <label v-for="[path, title] in posters" :key="path" class="privacy-poster" :title="t(`config.${title}`)" :class="{ 'privacy-poster--selected': posterPath === path }">
              <img :src="`/${path}`" alt="" width="384" height="216" loading="lazy" />
              <input v-model="posterPath" type="radio" name="vdd_privacy_image" :value="path" :aria-label="t(`config.${title}`)" />
              <svg v-if="posterPath === path" aria-hidden="true" viewBox="0 0 24 24">
                <path d="m6 12 4 4 8-8" fill="none" stroke="currentColor" stroke-width="2.5" stroke-linecap="round" stroke-linejoin="round" />
              </svg>
            </label>
          </fieldset>
        </template>
      </MItem>
      <MValueDialog v-if="privacyEnabled" v-model="customPath" v-model:open="pathDialog" redact="path" :title="$t('config.vdd_privacy_custom')" :help="$t('config.vdd_privacy_path_help')" placeholder="C:\Pictures\poster.jpg" :browse="browsePoster" :browse-label="$t('_common.browse')" :ok-label="$t('_common.ok')" :cancel-label="$t('_common.cancel')" />
    </MGroup>
  </MSection>

  <MSection :title="x.sections.output.mode">
    <MModeCard
      v-model="modeModel" :resolutions="modeResolutions" :refreshes="modeRefreshes" :scales="SCALES" :target="targetName" :streaming="streamed"
      :live="live.live" :state="modeState" :error="modeError" :locale="locale" data-cfg="display_mode" @apply="live.apply"
    />
    <MGroup>
      <CfgSwitch :config="config" k="variable_refresh_rate" def="disabled" />
    </MGroup>
  </MSection>

  <MSection v-if="windows" :title="x.sections.output.headless">
    <MGroup>
      <MSwitchItem v-model="headless" data-cfg="vdd_headless_create" icon="desktop_access_disabled" :title="$t('config.vdd_headless_create')" :text="x.headless.text" :disabled="!store.canSaveProtected || !!store.busy.vdd_headless_create" />
    </MGroup>
  </MSection>

  <MExpander v-if="windows" v-model:open="open" :title="x.sections.output.advanced" :text="physical.length ? (physical.length === 1 ? x.display.countOne : x.display.countMany).replace('{n}', physical.length) : ''">
    <MGroup>
      <MItem data-cfg="capture_target" :title="$t('config.capture_target')" icon="tab" stack>
        <template #trail><span class="m-item__count">{{ t('config.experimental') }}</span></template>
        <template #control><MSeg v-model="captureTarget" block :label="$t('config.capture_target')" :options="targets" /></template>
      </MItem>
      <CfgField v-if="config.capture_target === 'window'" :config="config" k="window_title" :placeholder="x.display.windowPlaceholder" />
      <MFooter v-if="config.capture_target === 'window'">{{ x.display.windowText }}</MFooter>
      <MItem v-for="d in physical" :key="d.id" icon="monitor" :title="d.name" :text="d.id" plain />
      <MItem v-if="!physical.length" icon="monitor" :title="x.display.noneFound" plain />
    </MGroup>
  </MExpander>

  <MSnackbar v-model="screenoffSnack" :message="privacyEnabled ? t('config.vdd_privacy_applied') : t('config.screenoff_applied')" />
</template>

<style scoped>
.privacy-posters {
  display: grid;
  grid-template-columns: repeat(3, minmax(0, 1fr));
  gap: clamp(10px, 1.5vw, 16px);
  min-inline-size: 0;
  margin: 0;
  padding: 6px;
  border: 0;
}
.privacy-poster {
  position: relative;
  border-radius: clamp(8px, 1.5vw, 16px);
  background: var(--md-sys-color-surface-container);
}
.privacy-poster img {
  display: block;
  width: 100%;
  height: auto;
  border-radius: inherit;
}
.privacy-poster input {
  position: absolute;
  inset: 0;
  width: 100%;
  height: 100%;
  margin: 0;
  opacity: 0;
  cursor: pointer;
}
.privacy-poster:not(.privacy-poster--selected):hover {
  outline: 1px solid var(--md-sys-color-outline);
  outline-offset: 2px;
}
.privacy-poster--selected {
  outline: 1px solid var(--md-sys-color-primary);
  outline-offset: 2px;
}
.privacy-poster:has(:focus-visible) {
  outline: 3px dashed var(--md-sys-color-primary);
  outline-offset: 2px;
}
.privacy-poster svg {
  position: absolute;
  right: 5%;
  bottom: 8%;
  width: clamp(18px, 12%, 28px);
  border-radius: 50%;
  background: var(--md-sys-color-primary);
  color: var(--md-sys-color-on-primary);
  box-shadow: 0 0 0 2px white, 0 2px 6px #0004;
  pointer-events: none;
}
</style>
