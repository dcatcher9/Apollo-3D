<template>
  <Navbar></Navbar>
  <main id="content" class="container settings-page">
    <header class="settings-page-header">
      <h1>{{ $t('config.settings_title') }}</h1>
    </header>
    <div v-if="config" class="settings-layout form" @change.capture="markDirty" @input.capture="markDirty">
      <nav class="settings-nav" :aria-label="$t('config.settings_sections_label')">
        <button
          v-for="tab in primaryTabs"
          :key="tab.id"
          type="button"
          :aria-current="currentTab === tab.id ? 'page' : undefined"
          @click="selectTab(tab.id)"
        >
          {{ $t(tab.nameKey) }}
        </button>
        <div class="dropdown">
          <button
            class="dropdown-toggle"
            type="button"
            data-bs-toggle="dropdown"
            aria-expanded="false"
            :class="{ selected: advancedTabs.some(tab => tab.id === currentTab) }"
          >
            {{ advancedTabs.some(tab => tab.id === currentTab) ? currentTabName : $t('config.tab_advanced') }}
          </button>
          <div class="dropdown-menu">
            <button
              v-for="tab in advancedTabs"
              :key="tab.id"
              type="button"
              class="dropdown-item"
              :aria-current="currentTab === tab.id ? 'page' : undefined"
              @click="selectTab(tab.id)"
            >
              <i :class="tabIcon(tab.id)"></i>{{ $t(tab.nameKey) }}
            </button>
          </div>
        </div>
      </nav>
      <section class="settings-panel">
        <div v-if="configError" class="alert alert-danger" role="alert">{{ configError }}</div>
        <h2 v-if="!['essential', 'local-display'].includes(currentTab)" class="settings-section-name">
          {{ currentTabName }}
        </h2>

        <essentials v-if="currentTab === 'essential'" :config="config" :vdisplay="vdisplayStatus"></essentials>

        <general v-if="currentTab === 'general'" :config="config" @dirty="markDirty"> </general>

        <inputs v-if="currentTab === 'input'" :config="config"> </inputs>

        <audio-video v-if="currentTab === 'av'" :config="config" :vdisplay="vdisplayStatus"></audio-video>

        <local-display
          v-if="currentTab === 'local-display'"
          :config="config"
          @pending="localPending = $event"
          :settings-changed="localMonitorSettingsChanged"
        >
        </local-display>

        <network v-if="currentTab === 'network'" :config="config"> </network>

        <files v-if="currentTab === 'files'" :config="config"> </files>

        <advanced v-if="currentTab === 'advanced'" :config="config"> </advanced>

        <container-encoders :current-tab="currentTab" :config="config"> </container-encoders>
      </section>
    </div>

    <div v-else-if="configError" class="settings-loading">
      <div class="alert alert-danger" role="alert">{{ configError }}</div>
    </div>

    <div v-else class="settings-loading">
      <div><span class="spinner-border spinner-border-sm me-2"></span>{{ $t('config.settings_loading') }}</div>
    </div>

    <div
      v-if="config && (dirty || saved || saving || restarted || (currentTab === 'local-display' && localPending))"
      class="settings-savebar"
      role="status"
    >
      <div class="save-state">
        <strong v-if="restarted">{{ $t('config.save_restarting') }}</strong>
        <strong v-else-if="saved || (!dirty && localPending)">{{ $t('config.save_saved') }}</strong>
        <strong v-else-if="dirty">{{ $t('config.save_unsaved') }}</strong>
        <strong v-else>{{ $t('config.save_current') }}</strong>
        <span v-if="restarted">{{ $t('config.save_reconnect') }}</span>
        <span v-else-if="saved || (!dirty && localPending)">{{ $t('config.save_restart_to_apply') }}</span>
      </div>
      <button v-if="dirty" class="btn btn-apollo-quiet" type="button" :disabled="saving" @click="save">
        <i class="fa-solid fa-save me-1"></i> {{ $t('_common.save') }}
      </button>
      <button class="btn btn-apollo-primary" type="button" :disabled="saving || restarted" @click="apply">
        <span v-if="saving" class="spinner-border spinner-border-sm me-1"></span>
        <i v-else class="fa-solid fa-redo-alt me-1"></i>
        {{ $t('config.save_and_restart') }}
      </button>
    </div>
  </main>
</template>

<script>
import Navbar from './Navbar.vue'
import Essentials from './configs/tabs/Essentials.vue'
import General from './configs/tabs/General.vue'
import Inputs from './configs/tabs/Inputs.vue'
import Network from './configs/tabs/Network.vue'
import Files from './configs/tabs/Files.vue'
import Advanced from './configs/tabs/Advanced.vue'
import AudioVideo from './configs/tabs/AudioVideo.vue'
import LocalDisplay from './configs/tabs/LocalDisplay.vue'
import {
  localMonitorFingerprint,
  localDisplayFormFingerprint,
  migrateLocalDisplaySurface,
  rememberLocalMonitorDevices,
  rememberLocalMonitorTimingLimits,
  shutterMonitorSelected,
  validateLocalMonitorConfig,
} from './configs/local-monitor-config'
import { preparationCommands, validPacketSize } from './configs/settings-values'
import ContainerEncoders from './configs/tabs/ContainerEncoders.vue'
import { ApiError, getJson, postJson } from './api'

export default {
  components: {
    Navbar,
    Essentials,
    General,
    Inputs,
    Network,
    Files,
    Advanced,
    // They will be accessible via audio-video, container-encoders only.
    AudioVideo,
    LocalDisplay,
    ContainerEncoders,
  },
  data() {
    return {
      saved: false,
      restarted: false,
      saving: false,
      otherDirty: false,
      savedLocalForm: '',
      localPending: false,
      config: null,
      configError: '',
      loadedLocalMonitorFingerprint: '',
      currentTab: 'essential',
      vdisplayStatus: '1',
      editRevision: 0,
      // prettier-ignore
      tabs: [ // TODO: Move the options to each Component instead, encapsulate.
        {
          id: "essential",
          nameKey: "config.tab_essentials",
          options: {
            "local_ar_mode": "host",
          },
        },
        {
          id: "general",
          nameKey: "config.tab_general",
          options: {
            "locale": "en",
            "sunshine_name": "",
            "min_log_level": 2,
            "diagnostics": "disabled",
            "global_prep_cmd": [],
            "system_tray": "enabled",
            "hide_tray_controls": "disabled",
            "enable_pairing": "enabled",
            "enable_discovery": "enabled",
          },
        },
        {
          id: "input",
          nameKey: "config.tab_input",
          options: {
            "gamepad": "auto",
            "ds5_audio_haptics": "enabled",
            "ds4_back_as_touchpad_click": "enabled",
            "motion_as_ds4": "enabled",
            "touchpad_as_ds4": "enabled",
            "back_button_timeout": -1,
            "key_repeat_delay": 500,
            "key_repeat_frequency": 24.9,
            "always_send_scancodes": "enabled",
            "high_resolution_scrolling": "enabled",
            "native_pen_touch": "enabled",
            "forward_rumble": "enabled",
            "keybindings": "[0x10,0xA0,0x11,0xA2,0x12,0xA4]",  // todo: add this to UI
          },
        },
        {
          id: "av",
          nameKey: "config.tab_av",
          options: {
            "audio_sink": "",
            "virtual_sink": "",
            "microphone_enabled": "disabled",
            "microphone_sink": "",
            "adapter_name": "",
            "output_name": "",
            "max_bitrate": 0,
            "minimum_fps_target": 0,
            "virtual_display_restart_explorer": "off",
          },
        },
        {
          id: "local-display",
          nameKey: "config.tab_local_display",
          options: {
            "local_display_surface": "ar_glasses",
            "local_ar_virtual_display_only": "enabled",
            "local_monitor_display_id": "",
            "local_monitor_mode": "host",
            "local_monitor_emitter_port": "",
            "local_monitor_ir_protocol": 6,
            "local_monitor_frame_delay_us": 500,
            "local_monitor_frame_duration_us": 2000,
            "local_monitor_signal_spacing_us": 30,
            "local_monitor_flip_eyes": "disabled",
            "local_monitor_eye_repeats": 1,
            "local_monitor_emitter_averaging": "disabled",
          },
        },
        {
          id: "network",
          nameKey: "config.tab_network",
          options: {
            "address_family": "ipv4",
            "bind_address": "",
            "port": 47989,
            "origin_web_ui_allowed": "lan",
            "ping_timeout": 10000,
            "session_resume_grace": 60000,
            "packetsize": 0,
          },
        },
        {
          id: "files",
          nameKey: "config.tab_files",
          options: {
            "file_apps": "",
            "credentials_file": "",
            "log_path": "",
            "pkey": "",
            "cert": "",
            "file_state": "",
          },
        },
        {
          id: "advanced",
          nameKey: "config.tab_advanced",
          options: {
            "fec_percentage": 20,
            "sbs_3d_volume": "disabled",
            "sbs_3d_max_encode_width": 8192,
          },
        },
        {
          id: "nv",
          nameKey: "config.tab_nvenc",
          options: {
            "nvenc_preset": 1,
            "nvenc_twopass": "quarter_res",
            "nvenc_spatial_aq": "disabled",
            "nvenc_hevc_unidirectional_b": "enabled",
            "nvenc_split_encode": "enabled",
            "nvenc_vbv_increase": 100,
            "nvenc_realtime_hags": "enabled",
            "nvenc_latency_over_power": "enabled",
            "nvenc_opengl_vulkan_on_dxgi": "enabled"
          },
        },
      ],
    }
  },
  computed: {
    dirty() {
      return this.otherDirty || (this.config && localDisplayFormFingerprint(this.config) !== this.savedLocalForm)
    },
    localMonitorSettingsChanged() {
      return localMonitorFingerprint(this.config) !== this.loadedLocalMonitorFingerprint
    },
    primaryTabs() {
      return ['essential', 'local-display', 'general', 'input', 'av'].map(id => this.tabs.find(tab => tab.id === id))
    },
    advancedTabs() {
      return this.tabs.filter(tab => !this.primaryTabs.includes(tab))
    },
    currentTabName() {
      return this.$t(this.tabs.find(tab => tab.id === this.currentTab)?.nameKey || 'config.settings_advanced_settings')
    },
  },
  created() {
    getJson('./api/config')
      .then(r => {
        // Build the settings object completely before publishing it, so a failure below
        // shows the error instead of a half-populated form.
        const config = r

        // remove values we don't want in the config file
        delete config.status
        delete config.version
        migrateLocalDisplaySurface(config)
        delete config.ar_glass_devices

        this.vdisplayStatus = config.vdisplayStatus
        delete config.vdisplayStatus

        config.global_prep_cmd = preparationCommands(config.global_prep_cmd)
        for (const tab of this.tabs) {
          for (const [key, value] of Object.entries(tab.options)) {
            if (config[key] === undefined) config[key] = JSON.parse(JSON.stringify(value))
          }
        }
        this.loadedLocalMonitorFingerprint = localMonitorFingerprint(config)
        this.savedLocalForm = localDisplayFormFingerprint(config)
        this.config = config
      })
      .catch(e => {
        console.error(e)
        this.config = null
        this.configError = this.$t('config.settings_load_failed', { reason: String(e.message || e) })
      })
  },
  methods: {
    markDirty(event) {
      if (event?.target?.closest('[data-live-controls]')) return
      this.editRevision++
      this.configError = ''
      if (!event?.target?.closest('.local-display')) this.otherDirty = true
      this.saved = false
      this.restarted = false
    },
    selectTab(tabId) {
      this.currentTab = tabId
      window.location.hash = tabId
    },
    tabIcon(tabId) {
      const icons = {
        general: 'fa-solid fa-cog',
        input: 'fa-solid fa-gamepad',
        av: 'fa-solid fa-photo-video',
        'local-display': 'fa-solid fa-display',
        network: 'fa-solid fa-network-wired',
        files: 'fa-solid fa-folder-open',
        advanced: 'fa-solid fa-code',
        nv: 'fa-solid fa-microchip',
      }
      return icons[tabId] || 'fa-solid fa-circle'
    },
    serialize() {
      this.config.packetsize = validPacketSize(this.config.packetsize) ? Number(this.config.packetsize) : 0
      let config = JSON.parse(JSON.stringify(this.config))
      if (Array.isArray(config.global_prep_cmd)) {
        config.global_prep_cmd = config.global_prep_cmd.filter(cmd => cmd.do?.trim() || cmd.undo?.trim())
      }
      return config
    },
    async save() {
      if (this.saving || !this.config) return false
      const revision = this.editRevision
      this.saved = this.restarted = false
      this.saving = true
      this.configError = ''
      let checkingMonitor = false
      try {
        if (shutterMonitorSelected(this.config)) {
          checkingMonitor = true
          const context = await getJson('./api/local-monitor?inventory=1')
          if (revision !== this.editRevision) return false
          rememberLocalMonitorDevices(context.devices || [])
          rememberLocalMonitorTimingLimits(context.timing_limits || [])
          checkingMonitor = false
        }
        const errors = validateLocalMonitorConfig(this.config)
        if (errors.length) {
          this.configError = errors.map(error => this.$t(error.key, error.params)).join(' ')
          this.selectTab('local-display')
          return false
        }
        const config = this.serialize()
        for (const tab of this.tabs) {
          for (const [key, value] of Object.entries(tab.options)) {
            if (JSON.stringify(config[key]) === JSON.stringify(value)) delete config[key]
          }
        }
        await postJson('./api/config', config)
        // A newer edit still needs saving. Apply must not restart over it.
        if (revision !== this.editRevision) return false
        this.saved = true
        this.otherDirty = false
        this.savedLocalForm = localDisplayFormFingerprint(this.config)
        return true
      } catch (error) {
        const reason = String(error.message || error)
        this.configError = checkingMonitor
          ? this.$t('config.save_timing_limits_failed', { reason })
          : this.$t('config.save_failed', { reason })
        return false
      } finally {
        this.saving = false
      }
    },
    apply() {
      this.saved = this.restarted = false
      return this.save().then(result => {
        if (result === true) {
          this.restarted = true
          setTimeout(() => {
            this.saved = this.restarted = false
          }, 5000)
          // The host restarts instead of answering. Reload at once when it refused the request,
          // and a second after the connection dropped.
          postJson('./api/restart')
            .then(() => location.reload())
            .catch(e => {
              if (e instanceof ApiError) {
                location.reload()
                return
              }
              console.error(e)
              setTimeout(() => {
                location.reload()
              }, 1000)
            })
        }
      })
    },
  },
  mounted() {
    this.handleHash = () => {
      const key = window.location.hash.slice(1) || 'essential'
      const tab = this.tabs.find(item => item.id === key || Object.hasOwn(item.options, key))
      if (!tab) return
      this.currentTab = tab.id
      this.$nextTick(() => {
        if (key === tab.id) window.scrollTo(0, 0)
        else document.getElementById(key)?.scrollIntoView({ block: 'center' })
      })
    }
    this.handleHash()
    window.addEventListener('hashchange', this.handleHash)
  },
  beforeUnmount() {
    window.removeEventListener('hashchange', this.handleHash)
  },
}
</script>
