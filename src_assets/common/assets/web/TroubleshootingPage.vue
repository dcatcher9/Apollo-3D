<template>
  <Navbar></Navbar>
  <main id="content" class="container help-page">
    <header class="help-header">
      <span class="page-eyebrow">{{ $t('troubleshooting.eyebrow') }}</span>
      <h1>{{ $t('troubleshooting.title') }}</h1>
      <p>{{ $t('troubleshooting.intro') }}</p>
    </header>

    <section class="health-strip" :aria-label="$t('troubleshooting.health_label')">
      <div class="health-item">
        <div class="health-icon"><i class="fa-solid fa-check"></i></div>
        <div>
          <span>{{ $t('troubleshooting.host_service') }}</span><strong>{{ $t('troubleshooting.running') }}</strong>
        </div>
      </div>
      <div class="health-item">
        <div class="health-icon" :class="{ idle: !sessionActive }"><i class="fa-solid fa-satellite-dish"></i></div>
        <div>
          <span>{{ $t('troubleshooting.streaming_session') }}</span><strong>{{
            sessionActive ? $t('troubleshooting.session_active') : $t('troubleshooting.session_idle')
          }}</strong>
        </div>
      </div>
      <div class="health-item">
        <div class="health-icon" :class="{ warning: !virtualDisplayReady }">
          <i class="fa-solid fa-vr-cardboard"></i>
        </div>
        <div>
          <span>{{ $t('troubleshooting.virtual_display') }}</span><strong>{{ virtualDisplayLabel }}</strong>
        </div>
      </div>
    </section>

    <h2 class="section-heading">{{ $t('troubleshooting.quick_recovery') }}</h2>
    <section class="recovery-grid">
      <article class="recovery-card" id="close_apps">
        <div class="recovery-card-icon"><i class="fa-solid fa-stop"></i></div>
        <h2>{{ $t('troubleshooting.stop_session_title') }}</h2>
        <p>{{ $t('troubleshooting.stop_session_desc') }}</p>
        <div class="inline-result alert-success" v-if="closeAppStatus === true">
          {{ $t('troubleshooting.force_close_success') }}
        </div>
        <div class="inline-result alert-danger" v-if="closeAppStatus === false">
          {{ $t('troubleshooting.force_close_error') }}
        </div>
        <button class="btn-apollo-danger" :disabled="closeAppPressed || !sessionActive" @click="closeApp">
          <span v-if="closeAppPressed" class="spinner-border spinner-border-sm me-1"></span>
          {{ sessionActive ? $t('troubleshooting.stop_session') : $t('troubleshooting.no_active_session') }}
        </button>
      </article>

      <article class="recovery-card" id="restart">
        <div class="recovery-card-icon"><i class="fa-solid fa-redo-alt"></i></div>
        <h2>{{ $t('troubleshooting.restart_apollo') }}</h2>
        <p>{{ $t('troubleshooting.restart_apollo_desc') }}</p>
        <div class="inline-result alert-success" v-if="serverRestarting">
          {{ $t('troubleshooting.restart_apollo_success') }}
        </div>
        <button class="btn-apollo-primary" :disabled="serverQuitting || serverRestarting" @click="restart">
          <span v-if="serverRestarting" class="spinner-border spinner-border-sm me-1"></span>
          {{ $t('troubleshooting.restart_host') }}
        </button>
      </article>
    </section>

    <section class="details-card" id="logs" aria-labelledby="debug-log-heading">
      <header class="log-card-heading">
        <div>
          <h2 id="debug-log-heading">{{ $t('troubleshooting.debug_log') }}</h2>
          <p>{{ $t('troubleshooting.debug_log_desc') }}</p>
        </div>
        <span class="log-live-state">{{ $t('troubleshooting.auto_refresh') }}</span>
      </header>
      <div class="details-content">
        <div class="log-tools">
          <p>{{ $t('troubleshooting.logs_desc') }}</p>
          <div class="log-actions">
            <input
              type="text"
              class="form-control form-control-sm"
              v-model="logFilter"
              :placeholder="$t('troubleshooting.logs_find')"
            />
            <button class="btn btn-outline-secondary btn-sm" type="button" @click="refreshLogs">
              <i class="fa-solid fa-rotate me-1"></i> {{ $t('troubleshooting.refresh') }}
            </button>
            <button class="btn btn-outline-secondary btn-sm" type="button" @click="copyLogs">
              <i class="fa-solid fa-copy me-1"></i> {{ $t('troubleshooting.copy') }}
            </button>
          </div>
        </div>
        <div class="troubleshooting-logs">{{ actualLogs }}</div>
      </div>
    </section>

    <details class="details-card" :open="advancedRecoveryOpen" @toggle="advancedRecoveryOpen = $event.target.open">
      <summary><i class="fa-solid fa-tools"></i> {{ $t('troubleshooting.advanced_recovery') }}</summary>
      <div class="details-content advanced-actions">
        <article class="advanced-action" id="quit">
          <h3>{{ $t('troubleshooting.quit_apollo') }}</h3>
          <p>{{ $t('troubleshooting.quit_apollo_desc') }}</p>
          <div class="inline-result alert-success" v-if="serverQuit || serverQuitting">
            {{
              serverQuitting
                ? $t('troubleshooting.quit_apollo_success_ongoing')
                : $t('troubleshooting.quit_apollo_success')
            }}
          </div>
          <button class="btn btn-outline-danger btn-sm" :disabled="serverQuitting || serverRestarting" @click="quit">
            {{ $t('troubleshooting.quit_apollo') }}
          </button>
        </article>
      </div>
    </details>
  </main>
</template>

<script>
import Navbar from './Navbar.vue'
import { startVisibilityPolling } from './visibility-polling'
import { ApiError, apiFetch, getJson, postJson } from './api'
import { virtualDisplayStatus } from './virtual-display-status'

export default {
  components: {
    Navbar,
  },
  inject: ['i18n'],
  data() {
    return {
      closeAppPressed: false,
      closeAppStatus: null,
      logs: this.i18n.t('apps.loading'),
      logFilter: null,
      stopPolling: null,
      serverRestarting: false,
      serverQuitting: false,
      serverQuit: false,
      currentApp: '',
      vdisplayStatus: '1',
      advancedRecoveryOpen: location.hash === '#quit',
    }
  },
  computed: {
    sessionActive() {
      return Boolean(this.currentApp)
    },
    virtualDisplayReady() {
      return virtualDisplayStatus(this.vdisplayStatus).tone === 'success'
    },
    virtualDisplayLabel() {
      return this.i18n.t(virtualDisplayStatus(this.vdisplayStatus).labelKey)
    },
    actualLogs() {
      if (!this.logFilter) return this.logs
      let lines = this.logs.split('\n')
      lines = lines.filter(x => x.indexOf(this.logFilter) !== -1)
      return lines.join('\n')
    },
  },
  created() {
    this.stopPolling = startVisibilityPolling(() => Promise.all([this.refreshLogs(), this.refreshHostState()]), 5000)
  },
  beforeUnmount() {
    this.stopPolling?.()
  },
  methods: {
    refreshHostState() {
      return Promise.all([getJson('./api/config'), getJson('./api/apps')])
        .then(([config, apps]) => {
          this.vdisplayStatus = config.vdisplayStatus
          this.currentApp = apps.current_app || ''
        })
        .catch(error => console.error('Error fetching host state:', error))
    },
    refreshLogs() {
      return apiFetch('./api/logs')
        .then(response => {
          // Retrieve the Content-Type header
          const contentType = response.headers.get('Content-Type') || ''
          // Attempt to extract charset from the header
          const charsetMatch = contentType.match(/charset=([^;]+)/i)
          const charset = charsetMatch ? charsetMatch[1].trim() : 'utf-8'

          // Read response as an ArrayBuffer and decode it with the correct charset
          return response.arrayBuffer().then(buffer => {
            const decoder = new TextDecoder(charset)
            return decoder.decode(buffer)
          })
        })
        .then(text => {
          this.logs = text
        })
        .catch(error => console.error('Error fetching logs:', error))
    },
    closeApp() {
      this.closeAppPressed = true
      postJson('./api/apps/close')
        .then(
          r => r.status,
          e => {
            console.error(e)
            return false
          },
        )
        .then(status => {
          this.closeAppPressed = false
          this.closeAppStatus = status
          if (status) this.currentApp = ''
          setTimeout(() => {
            this.closeAppStatus = null
          }, 5000)
        })
    },
    copyLogs() {
      navigator.clipboard.writeText(this.actualLogs)
    },
    restart() {
      this.serverRestarting = true
      setTimeout(() => {
        this.serverRestarting = false
      }, 5000)
      postJson('./api/restart').catch(e => {
        if (!(e instanceof ApiError)) {
          this.serverRestarting = false
          console.error(e)
        }
        setTimeout(() => {
          location.reload()
        }, 1000)
      })
    },
    quit() {
      if (window.confirm(this.i18n.t('troubleshooting.quit_apollo_confirm'))) {
        this.serverQuitting = true
        // The host answers before it exits, so a 200 here is the success case; a dropped
        // connection means it already exited.
        postJson('./api/quit')
          .then(() => {
            this.serverQuitting = false
            this.serverQuit = true
          })
          .catch(e => {
            this.serverQuitting = false
            this.serverQuit = !(e instanceof ApiError)
            if (e instanceof ApiError) {
              alert(this.i18n.t('troubleshooting.quit_failed'))
            }
          })
      }
    },
  },
}
</script>
