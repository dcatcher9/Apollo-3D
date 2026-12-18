<template>
  <Navbar></Navbar>

  <main id="content" class="container apollo-page apollo-overview">
    <header class="apollo-page-header">
      <div>
        <p class="apollo-eyebrow">{{ $t('index.host_control') }}</p>
        <h1>{{ hostName }}</h1>
        <p class="apollo-page-intro">{{ $t('index.intro') }}</p>
      </div>
      <span class="apollo-state-pill" :class="`is-${overallState.tone}`" role="status">
        <span class="apollo-state-dot" aria-hidden="true"></span>
        {{ overallState.label }}
      </span>
    </header>

    <section class="apollo-hero" :class="`is-${overallState.tone}`" aria-labelledby="hero-title">
      <div class="apollo-hero-glow" aria-hidden="true"></div>
      <div class="apollo-hero-copy">
        <span class="apollo-hero-icon" aria-hidden="true">
          <i class="fa-solid" :class="hero.icon"></i>
        </span>
        <div>
          <p class="apollo-kicker">{{ hero.kicker }}</p>
          <h2 id="hero-title">{{ hero.title }}</h2>
          <p>{{ hero.description }}</p>
        </div>
      </div>
      <div class="apollo-hero-actions">
        <a v-if="hero.primaryHref" class="btn btn-apollo-primary" :href="hero.primaryHref">
          <i class="fa-solid" :class="hero.primaryIcon" aria-hidden="true"></i>
          {{ hero.primaryLabel }}
        </a>
        <button v-else class="btn btn-apollo-primary" type="button" :disabled="Boolean(actionBusy)" @click="endSession">
          <i class="fa-solid fa-stop" aria-hidden="true"></i>
          {{ actionBusy === 'end' ? $t('index.ending') : hero.primaryLabel }}
        </button>
        <a v-if="hero.secondaryHref" class="btn btn-apollo-quiet" :href="hero.secondaryHref">
          {{ hero.secondaryLabel }}
        </a>
      </div>
    </section>

    <div v-if="primaryIssue" class="apollo-notice" :class="`is-${primaryIssue.tone}`" role="alert">
      <span class="apollo-notice-icon" aria-hidden="true">
        <i class="fa-solid" :class="primaryIssue.icon"></i>
      </span>
      <div>
        <strong>{{ primaryIssue.title }}</strong>
        <p>{{ primaryIssue.message }}</p>
      </div>
      <a :href="primaryIssue.href"
        >{{ primaryIssue.action }} <i class="fa-solid fa-arrow-right" aria-hidden="true"></i
      ></a>
    </div>

    <div v-if="game3dSetupWaiting" class="apollo-notice is-warning" role="status">
      <span class="apollo-notice-icon" aria-hidden="true"><i class="fa-solid fa-gamepad"></i></span>
      <div>
        <strong>{{
          game3dSetup.game_name
            ? $t('index.game_waiting_title', { game: game3dSetup.game_name })
            : $t('index.game_waiting_title_unnamed')
        }}</strong>
        <p>{{ $t('index.game_waiting_desc') }}</p>
      </div>
      <a href="#game3d-setup" @click.prevent="showGame3dSetup"
        >{{ $t('index.review') }} <i class="fa-solid fa-arrow-down" aria-hidden="true"></i
      ></a>
    </div>

    <div v-if="actionError" class="apollo-notice is-danger" role="alert">
      <span class="apollo-notice-icon" aria-hidden="true"><i class="fa-solid fa-circle-exclamation"></i></span>
      <div>
        <strong>{{ $t('index.action_failed_title') }}</strong>
        <p>{{ actionError }}</p>
      </div>
    </div>

    <section class="apollo-section" aria-labelledby="readiness-title">
      <div class="apollo-section-heading">
        <div>
          <p class="apollo-kicker">{{ $t('index.at_a_glance') }}</p>
          <h2 id="readiness-title">{{ $t('index.readiness_title') }}</h2>
        </div>
        <button
          class="apollo-refresh-button"
          type="button"
          :disabled="refreshing"
          @click="loadOverview()"
          :aria-label="$t('index.refresh_host_status')"
        >
          <i class="fa-solid fa-rotate" :class="{ 'fa-spin': refreshing }" aria-hidden="true"></i>
          <span>{{ $t('index.refresh') }}</span>
        </button>
      </div>

      <div class="apollo-readiness-grid">
        <article v-for="item in readiness" :key="item.title" class="apollo-readiness-card" :class="`is-${item.tone}`">
          <div class="apollo-readiness-topline">
            <span class="apollo-readiness-icon" aria-hidden="true"><i class="fa-solid" :class="item.icon"></i></span>
            <span class="apollo-readiness-status">
              <span class="apollo-state-dot" aria-hidden="true"></span>
              {{ item.status }}
            </span>
          </div>
          <h3>{{ item.title }}</h3>
          <p>{{ item.description }}</p>
        </article>
      </div>
    </section>

    <section class="apollo-section" aria-labelledby="session-title">
      <div class="apollo-section-heading">
        <div>
          <p class="apollo-kicker">{{ $t('index.one_pc_one_stream') }}</p>
          <h2 id="session-title">{{ $t('index.current_session') }}</h2>
        </div>
        <span v-if="sessionState !== 'idle'" class="apollo-session-state" :class="`is-${sessionState}`">
          {{ sessionState === 'streaming' ? $t('index.status_streaming') : $t('index.waiting_to_reconnect') }}
        </span>
      </div>

      <article v-if="sessionState === 'idle'" class="apollo-session-card is-empty">
        <span class="apollo-empty-icon" aria-hidden="true"><i class="fa-solid fa-display"></i></span>
        <div class="apollo-empty-copy">
          <h3>{{ $t('index.no_active_session') }}</h3>
          <p>{{ pairedClients.length ? $t('index.idle_ready_desc') : $t('index.idle_pair_desc') }}</p>
        </div>
        <a class="btn btn-apollo-quiet" :href="pairedClients.length ? './apps' : './pin'">
          {{ pairedClients.length ? $t('index.open_library') : $t('index.pair_moonlight') }}
        </a>
      </article>

      <article v-else class="apollo-session-card">
        <div class="apollo-session-device">
          <span class="apollo-device-avatar" aria-hidden="true">
            <i class="fa-solid fa-vr-cardboard"></i>
          </span>
          <div>
            <p class="apollo-session-label">
              {{ sessionState === 'streaming' ? $t('index.streaming_to') : $t('index.session_retained_for') }}
            </p>
            <h3>{{ sessionDeviceName }}</h3>
            <p v-if="sessionState === 'waiting'">{{ $t('index.keeping_app_ready', { app: activeAppName }) }}</p>
            <p v-else>{{ $t('index.app_running', { app: activeAppName }) }}</p>
          </div>
        </div>

        <div class="apollo-session-details" :aria-label="$t('index.session_details')">
          <span><i class="fa-solid fa-window-maximize" aria-hidden="true"></i>{{ activeAppName }}</span>
        </div>

        <div class="apollo-session-actions">
          <button
            v-if="activeClient"
            class="btn btn-apollo-quiet"
            type="button"
            :disabled="Boolean(actionBusy)"
            @click="disconnectCurrent"
          >
            <i class="fa-solid fa-link-slash" aria-hidden="true"></i>
            {{ actionBusy === 'disconnect' ? $t('index.disconnecting') : $t('index.disconnect_device') }}
          </button>
          <button class="btn btn-apollo-danger" type="button" :disabled="Boolean(actionBusy)" @click="endSession">
            <i class="fa-solid fa-stop" aria-hidden="true"></i>
            {{ actionBusy === 'end' ? $t('index.ending') : $t('index.end_session') }}
          </button>
        </div>
      </article>
    </section>

    <game3d-setup :setup="game3dSetup" @update="game3dSetup = $event"></game3d-setup>
    <local-monitor-session></local-monitor-session>

    <footer class="apollo-overview-footer">
      <span>{{ $t('index.devices_paired', { count: pairedClients.length }, pairedClients.length) }}</span>
      <span aria-hidden="true">•</span>
      <a href="./troubleshooting#logs">{{ $t('index.debug_log') }}</a>
      <span aria-hidden="true">•</span>
      <a href="./troubleshooting">{{ $t('index.help_diagnostics') }}</a>
      <span v-if="config && config.version" aria-hidden="true">•</span>
      <span v-if="config && config.version">Sunshine 3D {{ config.version }}</span>
    </footer>
  </main>
</template>

<script>
import Navbar from './Navbar.vue'
import Game3dSetup from './Game3dSetup.vue'
import LocalMonitorSession from './LocalMonitorSession.vue'
import { startVisibilityPolling } from './visibility-polling'
import { getJson, postJson } from './api'
import { virtualDisplayStatus } from './virtual-display-status'

export default {
  components: { Navbar, Game3dSetup, LocalMonitorSession },
  data() {
    return {
      config: null,
      apps: [],
      currentApp: '',
      pairedClients: [],
      game3dSetup: null,
      runtime: null,
      loading: true,
      refreshing: false,
      apiError: '',
      actionError: '',
      actionBusy: '',
      stopOverviewPolling: null,
    }
  },
  async created() {
    const initialRequest = this.loadOverview()
    this.stopOverviewPolling = startVisibilityPolling(() => this.loadOverview(), 5000, { initialRequest })
    await initialRequest
    // The tray notice opens this page at the setup card, which does not exist until the first
    // load has rendered it, so the browser's own jump to the anchor finds nothing.
    if (window.location.hash === '#game3d-setup') this.$nextTick(() => this.showGame3dSetup())
  },
  beforeUnmount() {
    this.stopOverviewPolling?.()
  },
  computed: {
    game3dSetupWaiting() {
      return Boolean(
        this.game3dSetup?.detected && this.game3dSetup.state === 'ready_to_install' && this.game3dSetup.identity,
      )
    },
    hostName() {
      return this.config?.sunshine_name || 'Sunshine 3D'
    },
    activeClient() {
      return this.pairedClients.find(client => client.connected) || null
    },
    activeApp() {
      return this.apps.find(app => app.uuid === this.currentApp) || null
    },
    activeAppName() {
      return this.activeApp?.name || (this.currentApp ? this.$t('index.desktop') : this.$t('index.desktop_session'))
    },
    sessionDeviceName() {
      if (this.activeClient) return this.activeClient.name || this.$t('index.remote_device')
      return this.$t('index.your_remote_device')
    },
    sessionState() {
      if (this.activeClient) return 'streaming'
      if (this.currentApp) return 'waiting'
      return 'idle'
    },
    latestFatal() {
      return this.runtime?.latest_fatal || ''
    },
    encoderReady() {
      return this.runtime?.encoder_ready === true
    },
    depthLoading() {
      return (
        this.runtime?.stream_depth === 'loading' ||
        (this.runtime?.stream_depth === 'inactive' && this.runtime?.depth_model === 'building')
      )
    },
    depthReady() {
      return (
        this.runtime?.stream_depth === 'ready' ||
        (this.runtime?.stream_depth === 'inactive' && this.runtime?.depth_model === 'ready')
      )
    },
    depthError() {
      return (
        this.runtime?.stream_depth === 'failed' ||
        (this.runtime?.stream_depth === 'inactive' && this.runtime?.depth_model === 'failed')
      )
    },
    virtualDisplayStatus() {
      if (!this.config) {
        return {
          status: this.loading ? this.$t('index.status_checking') : this.$t('_common.auto'),
          tone: 'neutral',
          description: this.$t('index.private_display_auto_desc'),
        }
      }
      const { labelKey, tone, detailKey } = virtualDisplayStatus(this.config.vdisplayStatus)
      return { status: this.$t(labelKey), tone, description: this.$t(detailKey) }
    },
    overallState() {
      if (this.apiError || this.latestFatal) return { label: this.$t('index.status_needs_attention'), tone: 'danger' }
      if (this.activeClient) return { label: this.$t('index.status_streaming'), tone: 'active' }
      if (this.currentApp) return { label: this.$t('index.status_reconnecting'), tone: 'warning' }
      if (this.loading) return { label: this.$t('index.status_checking'), tone: 'neutral' }
      return { label: this.$t('index.status_ready'), tone: 'success' }
    },
    hero() {
      if (this.apiError || this.latestFatal) {
        return {
          kicker: this.$t('index.hero_attention_kicker'),
          title: this.$t('index.hero_attention_title'),
          description: this.$t('index.hero_attention_desc'),
          icon: 'fa-triangle-exclamation',
          primaryLabel: this.$t('index.view_diagnostics'),
          primaryIcon: 'fa-stethoscope',
          primaryHref: './troubleshooting',
          secondaryLabel: this.$t('index.open_settings'),
          secondaryHref: './config',
        }
      }
      if (this.activeClient) {
        return {
          kicker: this.$t('index.hero_live_kicker'),
          title: this.activeClient.name
            ? this.$t('index.hero_live_title', { device: this.activeClient.name })
            : this.$t('index.hero_live_title_unnamed'),
          description: this.$t('index.hero_live_desc', { app: this.activeAppName }),
          icon: 'fa-vr-cardboard',
          primaryLabel: this.$t('index.manage_device'),
          primaryIcon: 'fa-mobile-screen-button',
          primaryHref: './pin',
          secondaryLabel: this.$t('index.open_library'),
          secondaryHref: './apps',
        }
      }
      if (this.currentApp) {
        return {
          kicker: this.$t('index.hero_resume_kicker'),
          title: this.$t('index.hero_resume_title'),
          description: this.$t('index.hero_resume_desc', { app: this.activeAppName }),
          icon: 'fa-clock-rotate-left',
          primaryLabel: this.$t('index.end_session'),
          primaryIcon: 'fa-stop',
          primaryHref: '',
          secondaryLabel: this.$t('index.open_library'),
          secondaryHref: './apps',
        }
      }
      if (!this.pairedClients.length) {
        return {
          kicker: this.$t('index.hero_pair_kicker'),
          title: this.$t('index.hero_pair_title'),
          description: this.$t('index.hero_pair_desc'),
          icon: 'fa-link',
          primaryLabel: this.$t('index.pair_moonlight'),
          primaryIcon: 'fa-qrcode',
          primaryHref: './pin',
          secondaryLabel: this.$t('index.check_settings'),
          secondaryHref: './config',
        }
      }
      return {
        kicker: this.$t('index.hero_ready_kicker'),
        title: this.$t('index.hero_ready_title'),
        description: this.$t('index.hero_ready_desc'),
        icon: 'fa-check',
        primaryLabel: this.$t('index.pair_another_device'),
        primaryIcon: 'fa-plus',
        primaryHref: './pin',
        secondaryLabel: this.$t('index.open_library'),
        secondaryHref: './apps',
      }
    },
    primaryIssue() {
      if (this.apiError) {
        return {
          tone: 'danger',
          icon: 'fa-cloud-arrow-down',
          title: this.$t('index.issue_host_unavailable'),
          message: this.apiError,
          action: this.$t('index.open_diagnostics'),
          href: './troubleshooting',
        }
      }
      if (this.latestFatal) {
        return {
          tone: 'danger',
          icon: 'fa-circle-exclamation',
          title: this.$t('index.issue_startup_problem'),
          message: this.latestFatal,
          action: this.$t('index.view_logs'),
          href: './troubleshooting#logs',
        }
      }
      if (this.virtualDisplayStatus.tone === 'danger' || this.virtualDisplayStatus.tone === 'warning') {
        return {
          tone: 'warning',
          icon: 'fa-display',
          title: this.$t('index.issue_private_display'),
          message: this.virtualDisplayStatus.description,
          action: this.$t('index.open_display_settings'),
          href: './config#av',
        }
      }
      if (this.depthError) {
        return {
          tone: 'warning',
          icon: 'fa-cubes',
          title: this.$t('index.issue_ai3d_title'),
          message: this.$t('index.issue_ai3d_desc'),
          action: this.$t('index.view_diagnostics'),
          href: './troubleshooting#logs',
        }
      }
      return null
    },
    readiness() {
      const streaming = this.latestFatal
        ? {
            status: this.$t('index.status_needs_attention'),
            tone: 'danger',
            description: this.$t('index.streaming_fatal_desc'),
          }
        : this.activeClient
          ? {
              status: this.$t('index.status_streaming'),
              tone: 'active',
              description: this.activeClient.name
                ? this.$t('index.streaming_active_desc', { app: this.activeAppName, device: this.activeClient.name })
                : this.$t('index.streaming_active_desc_unnamed', { app: this.activeAppName }),
            }
          : this.encoderReady
            ? {
                status: this.$t('index.status_ready'),
                tone: 'success',
                description: this.$t('index.streaming_ready_desc'),
              }
            : {
                status: this.loading ? this.$t('index.status_checking') : this.$t('_common.auto'),
                tone: 'neutral',
                description: this.$t('index.streaming_auto_desc'),
              }

      const ai3d = this.depthError
        ? {
            status: this.$t('index.status_needs_attention'),
            tone: 'warning',
            description: this.$t('index.ai3d_error_desc'),
          }
        : this.depthReady
          ? { status: this.$t('index.status_ready'), tone: 'success', description: this.$t('index.ai3d_ready_desc') }
          : {
              status:
                this.loading || this.depthLoading
                  ? this.$t('index.status_checking')
                  : this.$t('index.status_on_demand'),
              tone: 'neutral',
              description: this.$t('index.ai3d_on_demand_desc'),
            }

      return [
        { title: this.$t('index.card_2d_streaming'), icon: 'fa-display', ...streaming },
        { title: this.$t('index.card_ai3d'), icon: 'fa-cubes', ...ai3d },
        { title: this.$t('index.card_private_display'), icon: 'fa-user-shield', ...this.virtualDisplayStatus },
      ]
    },
  },
  methods: {
    showGame3dSetup() {
      document.getElementById('game3d-setup')?.scrollIntoView({ behavior: 'smooth', block: 'start' })
    },
    async loadOverview() {
      if (this.refreshing) return
      this.refreshing = true
      try {
        const requests = [
          getJson('./api/config'),
          getJson('./api/clients/list'),
          getJson('./api/apps'),
          getJson('./api/game3d/setup').catch(() => ({ state: 'unavailable' })),
        ]
        requests.push(getJson('./api/runtime-status'))
        const [config, clients, apps, game3dSetup, runtime] = await Promise.all(requests)
        this.config = config
        this.pairedClients = Array.isArray(clients.named_certs) ? clients.named_certs : []
        this.apps = Array.isArray(apps.apps) ? apps.apps : []
        this.currentApp = apps.current_app || ''
        this.game3dSetup = game3dSetup
        this.runtime = runtime
        this.apiError = ''
      } catch (error) {
        console.error(error)
        this.apiError = this.$t('index.overview_refresh_failed')
      } finally {
        this.loading = false
        this.refreshing = false
      }
    },
    async postAction(url, body) {
      const result = await postJson(url, body)
      if (result.status === false) throw new Error(result.error || this.$t('index.action_failed_fallback'))
      return result
    },
    async disconnectCurrent() {
      if (!this.activeClient || this.actionBusy) return
      this.actionBusy = 'disconnect'
      this.actionError = ''
      try {
        await this.postAction('./api/clients/disconnect', { uuid: this.activeClient.uuid })
        window.setTimeout(() => this.loadOverview(), 750)
      } catch (error) {
        this.actionError = error.message
      } finally {
        this.actionBusy = ''
      }
    },
    async endSession() {
      if (this.actionBusy) return
      if (!window.confirm(this.$t('index.end_session_confirm'))) return
      this.actionBusy = 'end'
      this.actionError = ''
      try {
        // Closing the app ends its session and disconnects the device, so a disconnect
        // after it finds nobody and reports a failure. Disconnect only without an app.
        if (this.currentApp) await this.postAction('./api/apps/close')
        else if (this.activeClient) await this.postAction('./api/clients/disconnect', { uuid: this.activeClient.uuid })
        window.setTimeout(() => this.loadOverview(), 750)
      } catch (error) {
        this.actionError = error.message
      } finally {
        this.actionBusy = ''
      }
    },
  },
}
</script>
