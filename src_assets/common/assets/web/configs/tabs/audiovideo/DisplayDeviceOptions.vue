<script setup>
import { computed } from 'vue'
import { MGroup, MInfo, MItem, MSection, MSeg, MStatusPills } from 'foundation-ui/vue'
import { useI18n } from 'vue-i18n'

const props = defineProps({
  platform: String,
  config: Object,
  runtimeStatus: Object,
  runtimeLoaded: Boolean,
  activePipeline: Object,
  localRuntimeAllowed: Boolean,
})

const { t } = useI18n()

const hdrAnalysisMode = computed({
  get: () => {
    const value = props.config.hdr_luminance_analysis
    if (value === true || value === 'true' || value === 'enabled' || value === 'on') return 'on'
    if (value === false || value === 'false' || value === 'disabled' || value === 'off') return 'off'
    return 'auto'
  },
  set: (mode) => {
    props.config.hdr_luminance_analysis = mode
  },
})

const hdrRuntimeViewState = computed(() => {
  if (!props.runtimeLoaded) {
    return { statusKey: 'config.hdr_runtime_status_loading', tone: 'muted' }
  }
  if (!props.runtimeStatus?.available) {
    return hdrAnalysisMode.value === 'off'
      ? { statusKey: '_common.disabled', tone: 'muted' }
      : { statusKey: 'config.hdr_runtime_status_unavailable', tone: 'muted' }
  }

  const pipeline = props.activePipeline
  if (!pipeline) {
    return hdrAnalysisMode.value === 'off'
      ? { statusKey: '_common.disabled', tone: 'muted' }
      : { statusKey: 'config.hdr_runtime_status_waiting', tone: 'ready' }
  }
  if (pipeline.hdr_mode === 'sdr') {
    return { statusKey: 'config.hdr_runtime_status_sdr', tone: 'muted' }
  }
  if (pipeline.analysis_failure_reason) {
    // In auto mode these two are the pipeline working as designed, not a problem to
    // report: the encoder cannot carry dynamic metadata, or the transfer function
    // and codec in use have no format between them (HLG over AV1).
    // A session without a negotiated dynamic HDR format keeps baseline HDR on
    // purpose, whatever the analysis mode says.
    const expectedFallback =
      pipeline.analysis_failure_reason === 'not_negotiated' ||
      (pipeline.analysis_mode === 'auto' &&
      (pipeline.analysis_failure_reason === 'encoder_unsupported' ||
        pipeline.analysis_failure_reason === 'format_unsupported'))
    return {
      statusKey: 'config.hdr_runtime_status_fallback',
      tone: expectedFallback ? 'muted' : 'warning',
    }
  }
  if (!pipeline.analysis_active) {
    return hdrAnalysisMode.value === 'off'
      ? { statusKey: '_common.disabled', tone: 'muted' }
      : { statusKey: 'config.hdr_runtime_status_fallback', tone: 'warning' }
  }
  if (!pipeline.scene_metadata_active) {
    return { statusKey: 'config.hdr_runtime_status_starting', tone: 'info' }
  }
  return { statusKey: 'config.hdr_runtime_status_active', tone: 'success' }
})

const hdrRuntimeBadges = computed(() => {
  const pipeline = props.activePipeline
  if (!pipeline || pipeline.hdr_mode === 'sdr') return []

  const badges = [pipeline.hdr_mode.toUpperCase()]
  if (pipeline.analysis_active) {
    for (const format of pipeline.metadata_formats ?? []) {
      badges.push(format === 'hdr10_plus' ? 'HDR10+' : format === 'hdr_vivid' ? 'HDR Vivid' : format)
    }
  }
  return badges
})

const hdrRuntimeConversionLabel = computed(() => {
  const path = props.activePipeline?.conversion_path
  if (!path) return ''
  if (path === 'amf_vpe_preferred') return t('config.amd_vpe_runtime')
  if (path === 'compute_shader_direct') return 'D3D11 Compute · Direct'
  if (path === 'compute_shader_scratch') return 'D3D11 Compute · Copy'
  return 'D3D11 Pixel Shader'
})

const hdrModes = computed(() => [
  { value: 'auto', label: t('config.hdr_luminance_analysis_auto') },
  { value: 'on', label: t('_common.enabled') },
  { value: 'off', label: t('_common.disabled') },
])
const hdrStateIcon = computed(() => ({ success: 'check_circle', warning: 'warning', info: 'sync', ready: 'check_circle', muted: 'info' }[hdrRuntimeViewState.value.tone] || 'info'))
// the runtime state of the analysis as labelled pills (what it does now, the conversion in use, the badges of the pipeline)
const statePills = computed(() => [
  { id: 'state', icon: hdrStateIcon.value, label: t(hdrRuntimeViewState.value.statusKey), tone: ({ ready: 'ok', success: 'ok', warning: 'warn', muted: 'off' })[hdrRuntimeViewState.value.tone] || '' },
  ...(hdrRuntimeConversionLabel.value ? [{ id: 'conv', icon: 'swap_horiz', label: t('config.capture_compute_shader'), value: hdrRuntimeConversionLabel.value }] : []),
  ...hdrRuntimeBadges.value.map((badge) => ({ id: `b-${badge}`, icon: 'tag', label: badge })),
])
</script>

<template>
  <template v-if="platform === 'windows'">
    <MSection>
      <MGroup>
        <MItem data-cfg="hdr_luminance_analysis" icon="hdr_auto" :title="$t('config.hdr_luminance_analysis')" stack>
          <template #trail><MInfo :text="$t('config.hdr_luminance_analysis_desc')" /></template>
          <template #control><MSeg v-model="hdrAnalysisMode" block :label="$t('config.hdr_luminance_analysis')" :options="hdrModes" /></template>
        </MItem>
      </MGroup>
      <MStatusPills v-if="localRuntimeAllowed" :items="statePills" :label="$t(hdrRuntimeViewState.statusKey)" />
    </MSection>
  </template>
</template>
