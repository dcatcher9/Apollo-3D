<template>
  <Navbar></Navbar>

  <main id="content" class="container apollo-page apollo-overview">
    <header class="dashboard-title">
      <h1>{{ $t('navbar.overview') }}</h1>
      <div class="host-status">
        <strong>{{ hostName }}</strong>
        <span class="apollo-state-pill" :class="`is-${overallState.tone}`" role="status"
          ><span class="apollo-state-dot"></span>{{ overallState.label }}</span
        >
        <button
          class="apollo-refresh-button"
          type="button"
          :disabled="refreshing"
          @click="refreshDashboard"
          :aria-label="$t('index.refresh_host_status')"
          :title="$t('index.refresh_host_status')"
        >
          <i class="fa-solid fa-rotate" :class="{ 'fa-spin': refreshing }"></i>
        </button>
      </div>
    </header>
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

    <local-monitor-session ref="display" />
    <div class="dashboard-grid">
      <section class="dashboard-card" aria-labelledby="session-title">
        <h2 id="session-title"><i class="fa-solid fa-vr-cardboard"></i>{{ $t('index.current_session') }}</h2>
        <div v-if="sessionState === 'idle'" class="idle-session">
          <strong>{{
            encoderReady && depthReady && !primaryIssue && pairedClients.length
              ? $t('index.hero_ready_title')
              : $t('index.no_active_session')
          }}</strong>
          <p>{{ pairedClients.length ? $t('index.idle_ready_desc') : $t('index.idle_pair_desc') }}</p>
          <div class="apollo-session-actions">
            <a class="btn btn-apollo-quiet" href="./pin"
              ><i class="fa-solid fa-plus"></i>{{ $t('index.pair_moonlight') }}</a
            >
            <a href="./apps">{{ $t('index.open_library') }} <i class="fa-solid fa-arrow-right"></i></a>
          </div>
        </div>
        <article v-else>
          <span class="apollo-session-state" :class="`is-${sessionState}`">{{
            sessionState === 'streaming' ? $t('index.status_streaming') : $t('index.waiting_to_reconnect')
          }}</span>
          <h3>{{ sessionDeviceName }}</h3>
          <p>
            {{
              $t(sessionState === 'waiting' ? 'index.keeping_app_ready' : 'index.app_running', { app: activeAppName })
            }}
          </p>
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

      <section class="dashboard-card" aria-labelledby="readiness-title">
        <h2 id="readiness-title"><i class="fa-solid fa-wave-square"></i>{{ $t('index.readiness_title') }}</h2>
        <details v-for="item in readiness" :key="item.title" class="readiness" :class="`is-${item.tone}`">
          <summary>
            <span>{{ item.title }}</span><strong><span class="apollo-state-dot"></span>{{ item.status }}</strong
            ><i class="fa-solid fa-chevron-down"></i>
          </summary>
          <p>{{ item.description }}</p>
        </details>
      </section>
    </div>
    <details ref="gameDetails" class="dashboard-card game-panel" :open="Boolean(game3dSetup?.detected)">
      <summary>
        <i class="fa-solid fa-gamepad"></i>{{ $t('game3d_setup.title') }}<i class="fa-solid fa-chevron-down"></i>
      </summary>
      <game3d-setup :setup="game3dSetup" @update="game3dSetup = $event" />
    </details>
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
    refreshDashboard() {
      this.loadOverview()
      this.$refs.display?.refresh(true)
    },
    showGame3dSetup() {
      this.$refs.gameDetails.open = true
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
<style scoped>
.dashboard-title,
.host-status,
.dashboard-card h2,
summary,
.readiness strong {
  display: flex;
  align-items: center;
  gap: 12px;
}
.dashboard-title {
  justify-content: space-between;
  flex-wrap: wrap;
  margin-bottom: 24px;
}
.dashboard-title h1 {
  font-size: var(--apollo-text-display);
  letter-spacing: -0.04em;
  font-weight: 730;
  margin: 0;
}
.host-status {
  min-width: 0;
  font-size: var(--apollo-text-caption);
}
.host-status strong {
  text-overflow: ellipsis;
  white-space: nowrap;
  overflow: hidden;
}
.host-status .apollo-refresh-button {
  min-width: 38px;
  justify-content: center;
  padding: 0;
}
.dashboard-grid {
  display: grid;
  grid-template-columns: repeat(2, minmax(0, 1fr));
  gap: 20px;
  margin: 20px 0;
}
.dashboard-card {
  padding: 23px 26px;
  background: var(--apollo-surface);
  border: 1px solid var(--apollo-border);
  border-radius: var(--apollo-radius-panel);
  overflow-wrap: anywhere;
}
.dashboard-card h2,
.game-panel > summary {
  font-size: var(--apollo-text-emphasis);
  letter-spacing: -0.015em;
  font-weight: 670;
}
.dashboard-card h2 {
  margin-bottom: 18px;
}
.dashboard-card h2 i,
.game-panel > summary i:first-child {
  color: var(--apollo-accent);
}
.dashboard-card h3 {
  font-size: var(--apollo-text-emphasis);
  margin: 12px 0 6px;
}
.dashboard-card p {
  color: var(--apollo-text-secondary);
  font-size: var(--apollo-text-caption);
  margin: 5px 0 20px;
}
.idle-session {
  font-size: var(--apollo-text-body);
}
.apollo-session-actions {
  gap: 16px;
  font-size: var(--apollo-text-caption);
}
.apollo-session-actions a {
  text-decoration: none;
  font-weight: 600;
}
summary {
  cursor: pointer;
  list-style: none;
}
summary::-webkit-details-marker {
  display: none;
}
.readiness + .readiness {
  border-top: 1px solid var(--apollo-border);
}
.readiness summary {
  font-size: var(--apollo-text-caption);
  padding: 10px 0;
}
.readiness strong {
  font-size: var(--apollo-text-caption);
  font-weight: 600;
  gap: 7px;
  margin-left: auto;
}
.readiness.is-success strong {
  color: var(--apollo-status-ok);
}
.readiness.is-active strong {
  color: var(--apollo-accent);
}
.readiness.is-warning strong {
  color: var(--apollo-status-warn);
}
.readiness.is-danger strong {
  color: var(--apollo-danger);
}
summary .fa-chevron-down {
  font-size: var(--apollo-text-small);
  color: var(--apollo-text-secondary);
}
details[open] > summary .fa-chevron-down {
  transform: rotate(180deg);
}
.game-panel > summary .fa-chevron-down {
  margin-left: auto;
}
@media (max-width: 760px) {
  .dashboard-grid {
    grid-template-columns: 1fr;
    gap: 14px;
    margin: 14px 0;
  }
  .dashboard-card {
    padding: 20px;
  }
  .dashboard-title {
    margin-bottom: 16px;
  }
  .host-status {
    flex: auto;
  }
  .host-status button {
    margin-left: auto;
  }
}
</style>
