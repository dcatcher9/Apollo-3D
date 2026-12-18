<template>
  <Navbar></Navbar>
  <main id="content" class="container settings-page">
    <header class="settings-page-header">
      <div>
        <span class="page-eyebrow">{{ $t('config.settings_eyebrow') }}</span>
        <h1>{{ $t('config.settings_title') }}</h1>
        <p>{{ $t('config.settings_intro') }}</p>
      </div>
    </header>

    <div v-if="config" class="settings-layout form" @change.capture="markDirty" @input.capture="markDirty">
      <aside class="settings-nav" :aria-label="$t('config.settings_sections_label')">
        <button
          class="settings-nav-button"
          :class="{ active: currentTab === 'essential' }"
          type="button"
          @click="selectTab('essential')"
        >
          <i class="fa-solid fa-sliders-h"></i>
          {{ $t('config.tab_essentials') }}
        </button>

        <div class="settings-nav-label">{{ $t('config.settings_more_control') }}</div>
        <button class="settings-nav-button" type="button" @click="advancedOpen = !advancedOpen">
          <i class="fa-solid fa-wrench"></i>
          {{ $t('config.settings_advanced_settings') }}
          <i class="fa-solid fa-chevron-down chevron" :class="{ open: advancedOpen }"></i>
        </button>

        <div v-show="advancedOpen" class="settings-advanced-list">
          <button
            v-for="tab in advancedTabs"
            :key="tab.id"
            class="settings-nav-button"
            :class="{ active: tab.id === currentTab }"
            type="button"
            @click="selectTab(tab.id)"
          >
            <i :class="tabIcon(tab.id)"></i>
            {{ $t(tab.nameKey) }}
          </button>
        </div>
      </aside>

      <section class="settings-panel">
        <div v-if="configError" class="alert alert-danger" role="alert">{{ configError }}</div>
        <header v-if="currentTab !== 'essential'" class="settings-panel-header">
          <div>
            <h2>{{ currentTabName }}</h2>
            <p>{{ $t('config.settings_advanced_desc') }}</p>
          </div>
          <span class="badge text-bg-secondary">{{ $t('config.settings_advanced_badge') }}</span>
        </header>

        <essentials v-if="currentTab === 'essential'" :config="config" :vdisplay="vdisplayStatus"></essentials>

        <general v-if="currentTab === 'general'" :config="config" @dirty="markDirty"> </general>

        <inputs v-if="currentTab === 'input'" :config="config"> </inputs>

        <audio-video v-if="currentTab === 'av'" :config="config" :vdisplay="vdisplayStatus"></audio-video>

        <local-display
          v-if="currentTab === 'local-display'"
          :config="config"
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

    <div v-if="config" class="settings-savebar" role="status">
      <div class="save-state">
        <strong v-if="restarted">{{ $t('config.save_restarting') }}</strong>
        <strong v-else-if="saved">{{ $t('config.save_saved') }}</strong>
        <strong v-else-if="dirty">{{ $t('config.save_unsaved') }}</strong>
        <strong v-else>{{ $t('config.save_current') }}</strong>
        <span v-if="restarted">{{ $t('config.save_reconnect') }}</span>
        <span v-else-if="saved">{{ $t('config.save_restart_to_apply') }}</span>
        <span v-else>{{ $t('config.save_stored') }}</span>
      </div>
      <button class="btn-apollo-quiet" type="button" :disabled="saving" @click="save">
        <i class="fa-solid fa-save me-1"></i> {{ $t('_common.save') }}
      </button>
      <button class="btn-apollo-primary" type="button" :disabled="saving" @click="apply">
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
      dirty: false,
      advancedOpen: false,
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
    localMonitorSettingsChanged() {
      return localMonitorFingerprint(this.config) !== this.loadedLocalMonitorFingerprint
    },
    advancedTabs() {
      return this.tabs.filter(tab => tab.id !== 'essential')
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
        this.config = config
      })
      .catch(e => {
        console.error(e)
        this.config = null
        this.configError = this.$t('config.settings_load_failed', { reason: String(e.message || e) })
      })
  },
  methods: {
    markDirty() {
      this.editRevision++
      this.configError = ''
      this.dirty = true
      this.saved = false
      this.restarted = false
    },
    selectTab(tabId) {
      this.currentTab = tabId
      if (tabId === 'essential') {
        history.replaceState(null, '', `${location.pathname}${location.search}`)
      } else {
        window.location.hash = tabId
        this.advancedOpen = true
      }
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
        this.dirty = false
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
          postJson('./api/restart').catch(e => {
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
    // Handle hashchange events
    const handleHash = () => {
      let hash = window.location.hash
      if (hash) {
        // remove the # from the hash
        let stripped_hash = hash.substring(1)

        this.tabs.forEach(tab => {
          if (tab.id === stripped_hash) {
            this.currentTab = tab.id
            if (tab.id !== 'essential') {
              this.advancedOpen = true
            }
          }
          Object.keys(tab.options).forEach(key => {
            if (key === stripped_hash) {
              this.currentTab = tab.id
              this.advancedOpen = true
            }
            if (key === stripped_hash) {
              // sleep for 2 seconds to allow the page to load
              setTimeout(() => {
                let element = document.getElementById(stripped_hash)
                if (element) {
                  window.location.hash = hash
                }
              }, 2000)
            }

            if (this.currentTab === tab.id) {
              // stop looping
              return true
            }
          })
        })
      }
    }

    // Call handleHash for the initial load
    handleHash()

    // Add hashchange event listener
    window.addEventListener('hashchange', handleHash)
  },
}
</script>
