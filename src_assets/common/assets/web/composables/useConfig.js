import { ref } from 'vue'
import { NVENC_DEFAULTS } from '../config/configTabs.js'
import { trackEvents } from '../config/telemetry.js'
import { hostData, keepKey } from './hostData.js'
import { apiFetch, apiJson } from '../utils/apiFetch.js'
import { deepClone, safeJsonParse } from '../utils/helpers.js'
import { validateListenerSettings } from '../utils/listenerSettings.js'
import { setRestartPlatform } from './restartKeys.js'

// 平台相关的标签页排除规则
const PLATFORM_EXCLUSIONS = {
  windows: ['vt', 'vaapi'],
  linux: ['amd', 'qsv', 'vt'],
  macos: ['amd', 'nv', 'qsv', 'vaapi'],
}

// 不参与默认值比较的键
const EXCLUDED_DEFAULT_KEYS = new Set(['resolutions', 'fps', 'adapter_name'])

export function parseHevcGopSize(value) {
  if (typeof value !== 'number' && (typeof value !== 'string' || value.trim() === '')) return undefined
  const size = Number(value)
  return Number.isInteger(size) && size >= -1 && size <= 1000 ? size : undefined
}

// 默认标签页配置
const DEFAULT_TABS = [
  {
    id: 'general',
    name: 'General',
    options: {
      locale: 'en',
      sunshine_name: '',
      min_log_level: 2,
      sleep_mode: 0,
      global_prep_cmd: '[]',
      notify_pre_releases: false,
      pin_prompt: 'fullscreen',
      system_tray: true,
      stop_on_last_video_session: false,
      stop_and_terminate_on_last_video_session: false,
      launch_splash: true,
      max_log_size_mb: 50,
      restore_log: false,
      fs_host_icon: '',
    },
  },
  {
    id: 'input',
    name: 'Input',
    options: {
      controller: 'enabled',
      gamepad: 'auto',
      client_gamepad_override: true,
      ds4_back_as_touchpad_click: 'enabled',
      motion_as_ds4: 'enabled',
      touchpad_as_ds4: 'enabled',
      back_button_timeout: -1,
      keyboard: 'enabled',
      clipboard_sync: 'enabled',
      key_repeat_delay: 500,
      key_repeat_frequency: 24.9,
      always_send_scancodes: 'enabled',
      key_rightalt_to_key_win: 'disabled',
      mouse: 'enabled',
      usb_forwarding_enabled: 'disabled',
      usb_forwarding_port: 0,
      high_resolution_scrolling: 'enabled',
      native_pen_touch: 'enabled',
      native_touchpad_optimization: 'enabled',
      virtual_mouse: 'enabled',
      capture_cursor: true,
      amf_draw_mouse_cursor: false,
      enable_dsu_server: 'disabled',
      dsu_server_port: 26760,
      keybindings: '[0x10,0xA0,0x11,0xA2,0x12,0xA4]',
    },
  },
  {
    id: 'av',
    name: 'Audio/Video',
    options: {
      stream_audio: true,
      audio_sink: '',
      virtual_sink: '',
      mat_live: 'disabled',
      keep_sink_default: false,
      microphone_redirect_backend: 'auto',
      stream_mic: true,
      usb_mic_default_input: false,
      install_steam_audio_drivers: 'enabled',
      output_name: '',
      hdr_luminance_analysis: 'auto',
      vdd_vulkan_hdr_bridge: 'enabled',
      nvenc_vdd_force_vsync: 'disabled',
      display_device_prep: 'no_operation',
      vdd_privacy_screen: 'disabled',
      vdd_privacy_image: 'privacy-screen/sunrise.jpg',
      vdd_reuse: 'disabled',
      resolution_change: 'automatic',
      manual_resolution: '',
      refresh_rate_change: 'automatic',
      manual_refresh_rate: '',
      dynamic_resolution_follow_display: 'enabled',
      hdr_prep: 'automatic',
      resolutions: '[1280x720,1920x1080,2560x1080,2560x1440,2560x1600,3440x1440,3840x2160]',
      fps: '[60,90,120,144]',
      max_bitrate: 0,
      variable_refresh_rate: 'disabled',
      minimum_fps_target: 0,
    },
  },
  {
    id: 'network',
    name: 'Network',
    options: {
      upnp: 'disabled',
      address_family: 'ipv4',
      bind_address: '',
      port: 47989,
      origin_web_ui_allowed: 'lan',
      external_ip: '',
      external_endpoints: '',
      lan_encryption_mode: 0,
      wan_encryption_mode: 1,
      close_verify_safe: 'disabled',
      mdns_broadcast: 'enabled',
      ping_timeout: 10000,
      pair_max_attempts: 10,
      fec_percentage: 20,
      fec_auto: 'disabled',
      fec_auto_max_percentage: 50,
      dscp_tagging: 'enabled',
      client_fingerprint_remote_rules: true,
      client_fingerprint_rules_url: '',
      client_fingerprint_rules_refresh_hours: 24,
      client_fingerprint_rules_certificate: '',
      network_external_check: 'enabled',
      network_external_endpoint: '',
      network_bypass_proxy: 'enabled',
      stun_servers: '',
      usb_wired_streaming_enabled: false,
    },
  },
  {
    id: 'files',
    name: 'Config Files',
    options: {
      file_apps: '',
      credentials_file: '',
      log_path: '',
      pkey: '',
      cert: '',
      file_state: '',
    },
  },
  {
    id: 'advanced',
    name: 'Advanced',
    options: {
      adapter_name: '',
      capture_target: 'display',
      capture_compute_shader: 'auto',
      window_title: '',
      wgc_disable_secure_desktop: false,
      input_activity_boost: true,
      input_activity_boost_fps: 60,
      input_activity_boost_window_ms: 150,
      downscaling_quality: 'balanced',
      vaapi_strict_rc_buffer: false,
      hevc_mode: 0,
      av1_mode: 0,
      capture: '',
      encoder: '',
    },
  },
  {
    id: 'encoders',
    name: 'Encoders',
    type: 'group',
    children: [
      {
        id: 'nv',
        name: 'NVIDIA NVENC Encoder',
        options: {
          nvenc_preset: NVENC_DEFAULTS.nvenc_preset,
          nvenc_frame_budget_guard: NVENC_DEFAULTS.nvenc_frame_budget_guard,
          nvenc_twopass: 'quarter_res',
          nvenc_spatial_aq: NVENC_DEFAULTS.nvenc_spatial_aq,
          nvenc_vbv_increase: 0,
          nvenc_lookahead_depth: 0,
          nvenc_lookahead_level: 'disabled',
          nvenc_temporal_filter: 'disabled',
          nvenc_rate_control: 'cbr',
          nvenc_target_quality: 0,
          nvenc_realtime_hags: 'enabled',
          nvenc_manage_driver_settings: 'enabled',
          nvenc_split_encode: 'driver_decides',
          nvenc_latency_over_power: 'enabled',
          nvenc_opengl_vulkan_on_dxgi: 'enabled',
          nvenc_h264_cavlc: 'disabled',
          nvenc_cuda_array_input: 'disabled',
        },
      },
      {
        id: 'qsv',
        name: 'Intel QuickSync Encoder',
        options: {
          qsv_preset: 'medium',
          qsv_coder: 'auto',
          qsv_slow_hevc: 'disabled',
        },
      },
      {
        id: 'amd',
        name: 'AMD AMF Encoder',
        options: {
          amd_usage: '',
          amd_rc: '',
          amd_enforce_hrd: '',
          amd_quality: '',
          amd_preanalysis: '',
          amd_vbaq: '',
          amd_coder: 'auto',
          amd_slices_per_frame: '0',
          amd_qvbr_quality: 23,
          amd_avcodec_compat: 'disabled',
          amd_vpe: 'disabled',
          amd_hevc_gop_size: -1,
          // AMF advanced (driver workarounds): empty string = driver default
          // (FFmpeg-aligned). Users can override per-property if troubleshooting
          // freezes or tuning latency. See issue #666 (RDNA4 26.5.x).
          amd_high_motion_qb: '',
          amd_lowlatency_mode: '',
          amd_multi_hw_instance: '',
          amd_input_queue_size: '',
          amd_av1_latency_mode: '',
        },
      },
      {
        id: 'vt',
        name: 'VideoToolbox Encoder',
        options: {
          vt_coder: 'auto',
          vt_software: 'auto',
          vt_realtime: 'enabled',
        },
      },
      {
        id: 'sw',
        name: 'Software Encoder',
        options: {
          sw_preset: 'superfast',
          sw_tune: 'zerolatency',
          min_threads: 2,
        },
      },
    ],
  },
]

/**
 * 安全解析 JSON
 */
const safeParseJSON = (str, fallback = []) => {
  if (!str) return fallback
  return safeJsonParse(str, fallback)
}

/**
 * 判断是否应该删除默认值
 */
const shouldDeleteDefault = (configData, tab, optionKey) => {
  if (EXCLUDED_DEFAULT_KEYS.has(optionKey)) return false

  const currentValue = configData[optionKey]
  const defaultValue = tab.options[optionKey]

  try {
    return JSON.stringify(JSON.parse(currentValue)) === JSON.stringify(JSON.parse(defaultValue))
  } catch {
    return String(currentValue) === String(defaultValue)
  }
}

/**
 * 遍历所有标签页选项
 */
const forEachTabOption = (tabs, callback) => {
  for (const tab of tabs) {
    if (tab.type === 'group' && tab.children) {
      for (const childTab of tab.children) {
        callback(childTab)
      }
    } else if (tab.options) {
      callback(tab)
    }
  }
}

/**
 * 序列化分辨率数组
 */
export const serializeResolutions = (resolutions) =>
  JSON.stringify(resolutions).replace(/","/g, ',').replace(/^\["/, '[').replace(/"\]$/, ']')

/**
 * 序列化 FPS 数组
 */
export const serializeFps = (fps) => JSON.stringify(fps).replace(/"/g, '')

/**
 * 解析分辨率字符串
 */
export const parseResolutions = (resStr) => {
  try {
    return JSON.parse((resStr || '').replace(/(\d+)x(\d+)/g, '"$1x$2"'))
  } catch {
    return []
  }
}

/**
 * 过滤有效的 FPS 值
 */
export const filterValidFps = (fps) => fps.filter((item) => +item >= 30 && +item <= 500)

export const normalizeEnabledDisabledValue = (value) => {
  if (value === undefined || value === null || value === '') return value

  const normalized = String(value).trim().toLowerCase()
  if (['true', 'yes', 'enable', 'enabled', 'on', '1'].includes(normalized)) return 'enabled'
  if (['false', 'no', 'disable', 'disabled', 'off', '0'].includes(normalized)) return 'disabled'

  return value
}

// The host reads these settings as plain strings and only the exact word "enabled" switches them on
// (network_pin.h, network_external.h): any other value is off. "on" or "true" must not become "enabled"
// here, or a save would drop the key as the default and the host would come back with the setting on.
export const normalizeExactEnabledValue = (value) => {
  if (value === undefined || value === null) return value

  return value === 'enabled' ? 'enabled' : 'disabled'
}

export const normalizeBooleanValue = (value) => {
  if (value === undefined || value === null || value === '') return value

  const normalized = String(value).toLowerCase()
  return ['true', 'yes', 'enable', 'enabled', 'on', '1'].includes(normalized)
}

const BOOLEAN_SWITCH_KEYS = [
  'notify_pre_releases',
  'system_tray',
  'stop_on_last_video_session',
  'stop_and_terminate_on_last_video_session',
  'launch_splash',
  'restore_log',
  'client_gamepad_override',
  'capture_cursor',
  'amf_draw_mouse_cursor',
  'stream_audio',
  'keep_sink_default',
  'stream_mic',
  'usb_mic_default_input',
  'client_fingerprint_remote_rules',
  'usb_wired_streaming_enabled',
  'wgc_disable_secure_desktop',
  'input_activity_boost',
  'vaapi_strict_rc_buffer',
]

const RISK_SEVERITY_WEIGHT = {
  critical: 3,
  high: 2,
  medium: 1,
}

const isEnabledValue = (value) => value === true || value === 'true' || value === 'enabled' || value === 1 || value === '1'

const hasCommandText = (cmd) => {
  if (!cmd) return false
  if (typeof cmd === 'string') return cmd.trim().length > 0
  return Boolean(String(cmd.do || cmd.cmd || cmd.undo || '').trim())
}

const hasElevatedCommand = (commands) => commands.some((cmd) => isEnabledValue(cmd?.elevated))

const compactValue = (value) => {
  if (Array.isArray(value)) return `${value.length}`
  if (value === undefined || value === null || value === '') return ''
  return String(value)
}

const riskLocaleKey = (id, field) => `config.risk_confirm.items.${id}.${field}`

const createRisk = (
  id,
  severity,
  { descriptionField = 'description', recoveryField = 'recovery', recoveryId = id, currentValue } = {},
) => {
  const risk = {
    id,
    severity,
    titleKey: riskLocaleKey(id, 'title'),
    descriptionKey: riskLocaleKey(id, descriptionField),
  }

  if (recoveryField) {
    risk.recoveryKey = riskLocaleKey(recoveryId, recoveryField)
  }

  if (currentValue !== undefined && currentValue !== null && currentValue !== '') {
    risk.currentValue = currentValue
  }

  return risk
}

/**
 * 配置管理组合式函数
 */
// The last answer of the host's configuration is kept by hostData (composables/hostData.js); these stay for the code that reads it directly.
export const CONFIG_CACHE_KEY = keepKey('config')
export const readCachedConfig = () => hostData.peek('config')

export function useConfig() {
  const validationError = ref('')
  const saveError = ref('')
  const platform = ref('')
  const saved = ref(false)
  const restarted = ref(false)
  const config = ref(null)
  const fps = ref([])
  const resolutions = ref([])
  const currentTab = ref('general')
  const global_prep_cmd = ref([])
  const tabs = ref([])

  // 原始配置快照
  const snapshots = ref({
    config: null,
    fps: null,
    resolutions: null,
    global_prep_cmd: null,
  })

  /**
   * 保存当前状态快照
   */
  const saveSnapshots = () => {
    snapshots.value = {
      config: deepClone(config.value),
      fps: deepClone(fps.value),
      resolutions: deepClone(resolutions.value),
      global_prep_cmd: deepClone(global_prep_cmd.value),
    }
  }

  /**
   * 初始化标签页配置
   */
  const initTabs = () => {
    tabs.value = deepClone(DEFAULT_TABS)
  }

  /**
   * 根据平台过滤标签页
   */
  const filterTabsByPlatform = (platformName) => {
    const exclusions = PLATFORM_EXCLUSIONS[platformName] || []

    tabs.value = tabs.value
      .map((tab) => {
        if (tab.type === 'group' && tab.children) {
          const filteredChildren = tab.children.filter((child) => !exclusions.includes(child.id))
          return filteredChildren.length > 0 ? { ...tab, children: filteredChildren } : null
        }
        return exclusions.includes(tab.id) ? null : tab
      })
      .filter(Boolean)
  }

  /**
   * 填充配置默认值
   */
  const fillDefaultValues = () => {
    forEachTabOption(tabs.value, (tab) => {
      for (const [key, defaultVal] of Object.entries(tab.options)) {
        if (config.value[key] === undefined) {
          config.value[key] = defaultVal
        }
      }
    })
  }

  /**
   * 解析特殊字段
   */
  const parseSpecialFields = () => {
    fps.value = safeParseJSON(config.value.fps)
    resolutions.value = parseResolutions(config.value.resolutions)
    global_prep_cmd.value = safeParseJSON(config.value.global_prep_cmd)

    // keep the same form the page compares and sends ("[]"), so a host that leaves the key out does not look like an edit
    config.value.global_prep_cmd = JSON.stringify(global_prep_cmd.value)
  }

  /**
   * 加载配置
   */
  // Stale-while-revalidate (the Web UI in the panel is as smooth as a native app, no blank page or spinner for data on this computer): the last answer of the host is kept
  // (CONFIG_CACHE_KEY) and the page draws from it at once; the fresh answer replaces it in place when it arrives, unless the person has already edited something in between.
  const applyConfigData = (data) => {
    platform.value = data.platform || ''
    setRestartPlatform(platform.value)
    filterTabsByPlatform(platform.value)

    const { platform: _, status, version, usb_forwarding_config_version, ...configData } = data
    configData.amd_avcodec_compat = normalizeEnabledDisabledValue(configData.amd_avcodec_compat)
    configData.amd_vpe = normalizeEnabledDisabledValue(configData.amd_vpe)
    configData.amd_hevc_gop_size = parseHevcGopSize(configData.amd_hevc_gop_size) ?? -1
    configData.dynamic_resolution_follow_display = normalizeEnabledDisabledValue(configData.dynamic_resolution_follow_display)
    configData.fec_auto = normalizeEnabledDisabledValue(configData.fec_auto)
    configData.dscp_tagging = normalizeEnabledDisabledValue(configData.dscp_tagging)
    configData.mat_live = normalizeEnabledDisabledValue(configData.mat_live)
    configData.network_bypass_proxy = normalizeExactEnabledValue(configData.network_bypass_proxy)
    configData.network_external_check = normalizeExactEnabledValue(configData.network_external_check)
    configData.nvenc_manage_driver_settings = normalizeEnabledDisabledValue(configData.nvenc_manage_driver_settings)
    configData.nvenc_spatial_aq = normalizeEnabledDisabledValue(configData.nvenc_spatial_aq)
    configData.nvenc_vdd_force_vsync = normalizeEnabledDisabledValue(configData.nvenc_vdd_force_vsync)
    configData.vdd_privacy_screen = normalizeEnabledDisabledValue(configData.vdd_privacy_screen)
    for (const key of BOOLEAN_SWITCH_KEYS) {
      configData[key] = normalizeBooleanValue(configData[key])
    }
    config.value = configData

    fillDefaultValues()
    parseSpecialFields()
    saveSnapshots()
  }

  const loadConfig = async () => {
    let drewFromCache = false
    let drawn = ''
    if (!config.value) {
      const cached = hostData.peek('config')
      if (cached) {
        try { applyConfigData(cached); drewFromCache = true; drawn = JSON.stringify(config.value) } catch (error) { console.error('The kept configuration could not be used:', error) }
      }
    }
    try {
      const data = await hostData.refresh('config')
      // an edit made on the kept values is the person's: the fresh answer does not take it away (the next load, after a save, applies it)
      if (drewFromCache && JSON.stringify(config.value) !== drawn) return
      applyConfigData(data)
    } catch (error) {
      console.error('Failed to load config:', error)
    }
  }

  /**
   * 序列化配置
   */
  const serialize = () => {
    config.value.resolutions = serializeResolutions(resolutions.value)
    fps.value = filterValidFps(fps.value)
    config.value.fps = serializeFps(fps.value)
    config.value.global_prep_cmd = JSON.stringify(global_prep_cmd.value)
  }

  /**
   * 构建当前配置的序列化快照，不修改响应式状态。
   */
  const buildCurrentSnapshot = () => {
    const currentConfig = deepClone(config.value || {})
    currentConfig.resolutions = serializeResolutions(resolutions.value)
    currentConfig.fps = serializeFps(filterValidFps([...fps.value]))
    currentConfig.global_prep_cmd = JSON.stringify(global_prep_cmd.value)

    return {
      config: currentConfig,
      global_prep_cmd: deepClone(global_prep_cmd.value),
    }
  }

  const addRisk = (risks, risk) => {
    if (risks.some((item) => item.id === risk.id)) return
    risks.push(risk)
  }

  const valueChanged = (currentConfig, key) => !isEqual(currentConfig[key], snapshots.value.config?.[key])

  const listChanged = (currentList, originalList) =>
    !isEqual(JSON.stringify(currentList), JSON.stringify(originalList || []))

  /**
   * 返回保存/应用前需要用户二次确认的风险项。
   */
  const getRiskyChanges = (action = 'save') => {
    if (!config.value || !snapshots.value.config) {
      return []
    }

    const current = buildCurrentSnapshot()
    const currentConfig = current.config
    const risks = []

    if (action === 'apply') {
      addRisk(risks, createRisk('restart', 'high'))
    }

    if (valueChanged(currentConfig, 'origin_web_ui_allowed') && currentConfig.origin_web_ui_allowed === 'wan') {
      addRisk(risks, createRisk('web_ui_wan', 'critical', { currentValue: currentConfig.origin_web_ui_allowed }))
    }

    if (valueChanged(currentConfig, 'upnp') && isEnabledValue(currentConfig.upnp)) {
      addRisk(risks, createRisk('upnp_enabled', 'high', { currentValue: currentConfig.upnp }))
    }

    if (valueChanged(currentConfig, 'wan_encryption_mode') && String(currentConfig.wan_encryption_mode) === '0') {
      addRisk(
        risks,
        createRisk('wan_encryption_disabled', 'critical', { currentValue: currentConfig.wan_encryption_mode }),
      )
    }

    if (valueChanged(currentConfig, 'pair_max_attempts') && Number(currentConfig.pair_max_attempts) === 0) {
      addRisk(risks, createRisk('pair_limit_disabled', 'high', { currentValue: currentConfig.pair_max_attempts }))
    }

    if (listChanged(current.global_prep_cmd, snapshots.value.global_prep_cmd)) {
      const commands = current.global_prep_cmd.filter(hasCommandText)
      if (commands.length > 0) {
        const elevated = hasElevatedCommand(commands)
        addRisk(
          risks,
          createRisk(elevated ? 'elevated_global_commands' : 'global_prep_commands', elevated ? 'critical' : 'high', {
            recoveryId: 'global_prep_commands',
            currentValue: String(commands.length),
          }),
        )
      }
    }

    const sensitiveFileKeys = ['credentials_file', 'pkey', 'cert', 'file_state']
    const changedSensitiveFiles = sensitiveFileKeys.filter((key) => valueChanged(currentConfig, key))
    if (changedSensitiveFiles.length > 0) {
      addRisk(risks, createRisk('sensitive_files_changed', 'high', { currentValue: changedSensitiveFiles.map((key) => `${key} → ${currentConfig[key] || 'default'}`).join('  ·  ') }))
    }

    if (
      valueChanged(currentConfig, 'display_device_prep') &&
      currentConfig.display_device_prep &&
      currentConfig.display_device_prep !== 'no_operation'
    ) {
      const onlyDisplay = currentConfig.display_device_prep === 'ensure_only_display'
      addRisk(
        risks,
        createRisk('display_device_prep', onlyDisplay ? 'critical' : 'high', {
          descriptionField: onlyDisplay ? 'only_display_description' : 'description',
          currentValue: currentConfig.display_device_prep,
        }),
      )
    }

    const displayModeKeys = ['resolution_change', 'manual_resolution', 'refresh_rate_change', 'manual_refresh_rate']
    if (displayModeKeys.some((key) => valueChanged(currentConfig, key))) {
      const resolutionActive = currentConfig.resolution_change && currentConfig.resolution_change !== 'no_operation'
      const refreshActive = currentConfig.refresh_rate_change && currentConfig.refresh_rate_change !== 'no_operation'

      if (resolutionActive || refreshActive) {
        addRisk(
          risks,
          createRisk('display_mode_change', 'medium', {
            currentValue: [
              compactValue(currentConfig.resolution_change),
              compactValue(currentConfig.manual_resolution),
              compactValue(currentConfig.refresh_rate_change),
              compactValue(currentConfig.manual_refresh_rate),
            ].filter(Boolean).join(' / '),
          }),
        )
      }
    }

    if (
      valueChanged(currentConfig, 'wgc_disable_secure_desktop') &&
      isEnabledValue(currentConfig.wgc_disable_secure_desktop)
    ) {
      addRisk(
        risks,
        createRisk('wgc_disable_secure_desktop', 'high', {
          currentValue: compactValue(currentConfig.wgc_disable_secure_desktop),
        }),
      )
    }

    if (valueChanged(currentConfig, 'capture') && ['amd'].includes(currentConfig.capture)) {
      addRisk(risks, createRisk('experimental_capture', 'medium', { currentValue: currentConfig.capture }))
    }

    return risks.sort((a, b) => RISK_SEVERITY_WEIGHT[b.severity] - RISK_SEVERITY_WEIGHT[a.severity])
  }

  /**
   * 移除默认值
   */
  const removeDefaultValues = (configData) => {
    forEachTabOption(tabs.value, (tab) => {
      for (const optionKey of Object.keys(tab.options)) {
        if (shouldDeleteDefault(configData, tab, optionKey)) {
          delete configData[optionKey]
        }
      }
    })
  }

  /**
   * 保存配置
   */
  const save = async () => {
    saved.value = false
    restarted.value = false
    validationError.value = ''
    saveError.value = ''
    validationError.value = validateListenerSettings(config.value)
    if (validationError.value) return false
    if (parseHevcGopSize(config.value.amd_hevc_gop_size ?? -1) === undefined) {
      validationError.value = 'config.amd_hevc_gop_size_desc'
      return false
    }
    serialize()

    const configData = deepClone(config.value)
    removeDefaultValues(configData)

    try {
      const configResult = await apiJson('/api/config', {
        method: 'POST',
        body: configData,
      })
      const generalConfigSaved = configResult.status === true || configResult.status === 'true'
      if (!generalConfigSaved) {
        throw new Error(configResult.error || 'Failed to save configuration')
      }

      saved.value = true

      if (saved.value) {
        trackEvents.configChanged(currentTab.value, 'save')
        saveSnapshots()
        window.dispatchEvent(new Event('sunshine:config-saved'))
      }

      return saved.value
    } catch (error) {
      console.error('Save failed:', error)
      saveError.value = error.message
      trackEvents.errorOccurred('config_save', error.message)
      return false
    }
  }

  /**
   * 应用配置（保存并重启）
   */
  const apply = async () => {
    saved.value = false
    restarted.value = false

    const result = await save()
    if (!result) return

    try {
      const response = await apiFetch('/api/restart?reason=settings', { method: 'POST' })
      // The native proxy can return 503 when Core exits before responding.
      // Treat that expected restart response like a successful restart.
      if (response.status !== 503 && !response.ok) throw new Error(`HTTP ${response.status}`)
      restarted.value = true
      setTimeout(() => {
        saved.value = false
        restarted.value = false
      }, 5000)
      trackEvents.userAction('config_applied')
    } catch (error) {
      saveError.value = error.message
      console.error('Failed to restart:', error)
    }
  }

  /**
   * 在标签页中查找目标
   */
  const findTabByHash = (hash) => {
    for (const tab of tabs.value) {
      if (tab.id === hash || (tab.options && Object.keys(tab.options).includes(hash))) {
        return tab
      }

      if (tab.type === 'group' && tab.children) {
        const childTab = tab.children.find(
          (child) => child.id === hash || Object.keys(child.options).includes(hash)
        )
        if (childTab) return childTab
      }
    }
    return null
  }

  /**
   * 处理哈希导航
   */
  const handleHash = () => {
    const hash = window.location.hash.slice(1)
    if (!hash) return

    const targetTab = findTabByHash(hash)
    if (targetTab) {
      currentTab.value = targetTab.id
      setTimeout(() => {
        document.getElementById(hash)?.scrollIntoView({ behavior: 'smooth' })
      }, 100)
    }
  }

  /**
   * 比较两个值是否相等
   */
  const isEqual = (a, b) => {
    if (a === b) return true
    if (a === undefined || b === undefined) return false

    try {
      return JSON.stringify(JSON.parse(a)) === JSON.stringify(JSON.parse(b))
    } catch {
      return String(a) === String(b)
    }
  }

  /**
   * 比较两个配置对象
   */
  const configsAreEqual = (current, original) => {
    const allKeys = new Set([...Object.keys(current), ...Object.keys(original)])

    for (const key of allKeys) {
      if (!isEqual(current[key], original[key])) {
        return false
      }
    }
    return true
  }

  /**
   * 检测是否有未保存的更改
   */
  // a key written to the host on its own (the public address of the remote access card): the page's model and its saved copy both take the value, so the page does not call it a change
  const markKeySaved = (key, value) => {
    if (config.value) config.value[key] = value
    if (snapshots.value.config) snapshots.value.config[key] = value
  }

  const hasUnsavedChanges = () => {
    if (!config.value || !snapshots.value.config) {
      return false
    }

    // 序列化当前配置用于比较
    const tempConfig = deepClone(config.value)
    tempConfig.resolutions = serializeResolutions(resolutions.value)
    tempConfig.fps = serializeFps(filterValidFps(fps.value))
    tempConfig.global_prep_cmd = JSON.stringify(global_prep_cmd.value)

    return !configsAreEqual(tempConfig, snapshots.value.config)
  }

  // the edits as a list for the window's unsaved state: every key whose value is not the one the host has, in the form the page compares
  const currentForCompare = () => {
    const current = deepClone(config.value)
    current.resolutions = serializeResolutions(resolutions.value)
    current.fps = serializeFps(filterValidFps(fps.value))
    current.global_prep_cmd = JSON.stringify(global_prep_cmd.value)
    return current
  }
  const changedEntries = () => {
    if (!config.value || !snapshots.value.config) return []
    const current = currentForCompare()
    const original = snapshots.value.config
    const out = []
    for (const key of new Set([...Object.keys(current), ...Object.keys(original)])) {
      // A field the host config never wrote is "not configured": the page's empty serialized
      // list is the same as missing, so a fresh install does not show phantom edits for the
      // fps/resolutions lists. Clearing a list the host has is still a real change.
      const before = original[key]
      const after = current[key]
      if (before === undefined && (after === '[]' || after === '' || (Array.isArray(after) && after.length === 0))) continue
      if (!isEqual(after, before)) out.push({ key, before, after })
    }
    return out
  }
  const setKey = (key, value) => {
    if (key === 'resolutions') resolutions.value = parseResolutions(value)
    else if (key === 'fps') fps.value = safeParseJSON(value)
    else if (key === 'global_prep_cmd') global_prep_cmd.value = safeParseJSON(value)
    if (value === undefined) delete config.value[key]
    else config.value[key] = deepClone(value)
  }
  const revertKey = (key) => { if (config.value && snapshots.value.config) setKey(key, snapshots.value.config[key]) }
  const restoreEntries = (entries) => { if (config.value) for (const e of entries) setKey(e.key, e.after) }
  const isLoaded = () => !!config.value && !!snapshots.value.config
  const pendingRisks = () => getRiskyChanges('save')

  return {
    changedEntries,
    revertKey,
    setKey,
    restoreEntries,
    isLoaded,
    pendingRisks,
    validationError,
    saveError,
    platform,
    saved,
    restarted,
    config,
    fps,
    resolutions,
    currentTab,
    global_prep_cmd,
    tabs,
    initTabs,
    loadConfig,
    save,
    apply,
    getRiskyChanges,
    handleHash,
    hasUnsavedChanges,
    markKeySaved,
  }
}
