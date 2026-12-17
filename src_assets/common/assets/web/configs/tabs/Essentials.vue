<script setup>
import { computed, inject } from 'vue'
import Host3dSubtitleApps from './Host3dSubtitleApps.vue'
import { virtualDisplayStatus } from '../../virtual-display-status'
import SettingSwitchRow from './SettingSwitchRow.vue'

const $t = inject('i18n').t

const props = defineProps({
  config: {
    type: Object,
    required: true,
  },
  vdisplay: {
    type: [String, Number],
    default: '1',
  },
})

const resumeWindows = [0, 30000, 60000, 300000]

const driverState = computed(() => virtualDisplayStatus(props.vdisplay))

const webAccess = computed(() => {
  const access = props.config.origin_web_ui_allowed || 'lan'
  if (access === 'pc') return $t('config.essentials_web_access_pc')
  if (access === 'wan') return $t('config.essentials_web_access_wan')
  return $t('config.essentials_web_access_lan')
})
</script>

<template>
  <div class="essentials-grid">
    <section class="settings-card settings-card-wide">
      <div class="settings-card-heading">
        <div class="settings-icon"><i class="fa-solid fa-desktop"></i></div>
        <div>
          <p class="settings-eyebrow">
            {{ $t('config.essentials_identity_eyebrow') }}
          </p>
          <h2>{{ $t('config.essentials_this_pc_title') }}</h2>
          <p>{{ $t('config.essentials_this_pc_desc') }}</p>
        </div>
      </div>

      <label class="simple-field" for="host-name">
        <span>{{ $t('config.essentials_computer_name') }}</span>
        <input
          id="host-name"
          v-model="config.sunshine_name"
          class="form-control"
          type="text"
          placeholder="Sunshine 3D"
        />
      </label>

      <SettingSwitchRow
        v-model="config.enable_discovery"
        :label="$t('config.essentials_discovery')"
        :description="$t('config.essentials_discovery_desc')"
      />

      <SettingSwitchRow
        v-model="config.enable_pairing"
        :label="$t('config.essentials_pairing')"
        :description="$t('config.essentials_pairing_desc')"
      />
    </section>

    <section class="settings-card">
      <div class="settings-card-heading compact">
        <div class="settings-icon"><i class="fa-solid fa-wave-square"></i></div>
        <div>
          <p class="settings-eyebrow">
            {{ $t('config.essentials_streaming_eyebrow') }}
          </p>
          <h2>{{ $t('config.essentials_session_title') }}</h2>
        </div>
      </div>

      <label class="simple-field" for="resume-window">
        <span>{{ $t('config.essentials_reconnect_window') }}</span>
        <select
          id="resume-window"
          v-model.number="config.session_resume_grace"
          class="form-select"
        >
          <option
            v-if="!resumeWindows.includes(Number(config.session_resume_grace))"
            :value="Number(config.session_resume_grace)"
          >
            {{
              $t('config.essentials_reconnect_custom', {
                seconds: Math.round(Number(config.session_resume_grace) / 1000),
              })
            }}
          </option>
          <option :value="0">
            {{ $t('config.essentials_reconnect_none') }}
          </option>
          <option :value="30000">
            {{ $t('config.essentials_reconnect_30s') }}
          </option>
          <option :value="60000">
            {{ $t('config.essentials_reconnect_1min') }}
          </option>
          <option :value="300000">
            {{ $t('config.essentials_reconnect_5min') }}
          </option>
        </select>
        <small>{{ $t('config.essentials_reconnect_window_desc') }}</small>
      </label>

      <Host3dSubtitleApps />
    </section>

    <section class="settings-card">
      <div class="settings-card-heading compact">
        <div class="settings-icon"><i class="fa-solid fa-shield-alt"></i></div>
        <div>
          <p class="settings-eyebrow">
            {{ $t('config.essentials_access_eyebrow') }}
          </p>
          <h2>{{ $t('config.essentials_host_controls_title') }}</h2>
        </div>
      </div>

      <div class="status-summary">
        <div>
          <span>{{ $t('config.essentials_web_interface') }}</span>
          <strong>{{ webAccess }}</strong>
        </div>
        <i class="fa-solid fa-wifi" aria-hidden="true"></i>
      </div>
      <p class="card-note">{{ $t('config.essentials_web_access_note') }}</p>
      <a class="quiet-link" href="#network"
        >{{ $t('config.essentials_review_network') }}
        <i class="fa-solid fa-arrow-right"></i
      ></a>
    </section>

    <section class="settings-card settings-card-wide">
      <div class="settings-card-heading compact">
        <div class="settings-icon">
          <i class="fa-solid fa-vr-cardboard"></i>
        </div>
        <div>
          <p class="settings-eyebrow">
            {{ $t('config.essentials_3d_readiness_eyebrow') }}
          </p>
          <h2>{{ $t('config.essentials_virtual_display_title') }}</h2>
        </div>
        <span class="status-pill" :class="`status-${driverState.tone}`">
          <span class="status-dot"></span>{{ $t(driverState.labelKey) }}
        </span>
      </div>
      <p class="card-note driver-note">{{ $t(driverState.detailKey) }}</p>
      <a
        v-if="driverState.tone !== 'success'"
        class="quiet-link"
        href="./troubleshooting"
      >
        {{ $t('config.essentials_open_diagnostics') }}
        <i class="fa-solid fa-arrow-right"></i>
      </a>
    </section>

    <section class="settings-card settings-card-wide tray-setting">
      <SettingSwitchRow
        v-model="config.system_tray"
        class="flush"
        :label="$t('config.essentials_tray')"
        :description="$t('config.essentials_tray_desc')"
      />
      <SettingSwitchRow
        v-model="config.virtual_display_restart_explorer"
        class="tray-taskbar-repair"
        off-value="off"
        :label="$t('config.virtual_display_restart_explorer')"
        :description="$t('config.virtual_display_restart_explorer_desc')"
      />
    </section>
  </div>
</template>

<style scoped>
.essentials-grid {
  display: grid;
  grid-template-columns: repeat(2, minmax(0, 1fr));
  gap: var(--apollo-space-lg);
}

.settings-card {
  min-width: 0;
  padding: var(--apollo-space-lg);
  border: 1px solid var(--apollo-border);
  border-radius: var(--apollo-radius-card);
  background: var(--apollo-surface);
  box-shadow: var(--apollo-shadow-card);
}

.settings-card-wide {
  grid-column: 1 / -1;
}

.settings-card-heading {
  display: flex;
  align-items: flex-start;
  gap: var(--apollo-space-md);
  margin-bottom: var(--apollo-space-lg);
}

.settings-card-heading.compact {
  align-items: center;
}

.settings-card-heading h2 {
  margin: 0;
  font-size: var(--apollo-text-emphasis);
  font-weight: 700;
}

.settings-card-heading p:not(.settings-eyebrow) {
  margin: var(--apollo-space-xs) 0 0;
  color: var(--apollo-text-secondary);
  font-size: var(--apollo-text-caption);
}

.settings-icon {
  display: grid;
  flex: 0 0 auto;
  width: var(--apollo-icon-inline);
  height: var(--apollo-icon-inline);
  place-items: center;
  border-radius: var(--apollo-radius-control);
  color: var(--apollo-accent);
  background: color-mix(in srgb, var(--apollo-accent-deep) 48%, transparent);
}

.settings-eyebrow {
  margin: 0 0 var(--apollo-space-xs);
  color: var(--apollo-text-disabled);
  font-size: var(--apollo-text-caption);
  font-weight: 750;
  letter-spacing: 0.08em;
  text-transform: uppercase;
}

.simple-field {
  display: grid;
  gap: var(--apollo-space-sm);
  margin-top: var(--apollo-space-lg);
  font-weight: 650;
}

.simple-field input,
.simple-field select {
  max-width: 34rem;
}

.simple-field small,
.card-note {
  color: var(--apollo-text-secondary);
  font-size: var(--apollo-text-caption);
  font-weight: 400;
}

.status-summary {
  display: flex;
  align-items: center;
  justify-content: space-between;
  padding: var(--apollo-space-md) var(--apollo-space-lg);
  border-radius: var(--apollo-radius-control);
  background: var(--apollo-surface-raised);
}

.status-summary > div {
  display: grid;
  gap: var(--apollo-space-xs);
}

.status-summary span {
  color: var(--apollo-text-secondary);
  font-size: var(--apollo-text-caption);
}

.status-summary i {
  color: var(--apollo-accent);
}

.card-note {
  margin: var(--apollo-space-md) 0;
}

.driver-note {
  margin-bottom: 0;
}

.quiet-link {
  display: inline-flex;
  align-items: center;
  gap: var(--apollo-space-sm);
  font-size: var(--apollo-text-caption);
  font-weight: 700;
  text-decoration: none;
}

.quiet-link i {
  font-size: var(--apollo-text-caption);
}

.status-pill {
  display: inline-flex;
  align-items: center;
  gap: var(--apollo-space-sm);
  margin-left: auto;
  padding: var(--apollo-space-xs) var(--apollo-space-sm);
  border-radius: var(--apollo-radius-pill);
  font-size: var(--apollo-text-caption);
  font-weight: 750;
  white-space: nowrap;
  background: var(--apollo-surface-raised);
}

.status-dot {
  width: 0.45rem;
  height: 0.45rem;
  border-radius: 50%;
  background: currentColor;
}

.status-success {
  color: var(--apollo-status-ok);
  background: color-mix(in srgb, var(--apollo-status-ok) 13%, transparent);
}

.status-warning {
  color: var(--apollo-status-warn);
  background: color-mix(in srgb, var(--apollo-status-warn) 15%, transparent);
}

.status-danger {
  color: var(--apollo-danger);
  background: color-mix(in srgb, var(--apollo-danger) 12%, transparent);
}

.tray-setting {
  padding-top: var(--apollo-space-lg);
  padding-bottom: var(--apollo-space-lg);
}

@media (max-width: 760px) {
  .essentials-grid {
    grid-template-columns: 1fr;
  }

  .settings-card-wide {
    grid-column: auto;
  }

  .settings-card-heading.compact {
    flex-wrap: wrap;
  }

  .status-pill {
    margin-left: 3.2rem;
  }
}
</style>
