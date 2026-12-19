<script setup>
import { computed, inject, onMounted, onUnmounted, ref } from 'vue'
import { getJson, postJson } from '../../api'
import { startVisibilityPolling } from '../../visibility-polling'
import { settingEnabled } from '../setting-enabled'

const $t = inject('i18n').t

const props = defineProps({
  config: {
    type: Object,
    default: null,
  },
  showingSessionHint: Boolean,
  embedded: {
    type: Boolean,
    default: false,
  },
})

const devices = ref([])
const error = ref('')
const savingId = ref('')
let stopPolling = null

const virtualDisplayOnlyEnabled = computed(() => {
  return settingEnabled(props.config?.local_ar_virtual_display_only, true)
})

const setVirtualDisplayOnly = event => {
  if (props.config) {
    props.config.local_ar_virtual_display_only = event.target.checked ? 'enabled' : 'disabled'
  }
}

const visibleDevices = computed(() => {
  if (!props.embedded) return devices.value
  return devices.value.filter(device => device.decision === 'approved')
})

const emit = defineEmits(['updated'])
const decisionError = ref('')
const loaded = ref(false)
const groups = computed(() => {
  const main = [],
    other = []
  for (const device of visibleDevices.value) {
    if (device.connected && device.decision !== 'rejected') main.push(device)
    else other.push(device)
  }
  main.sort((a, b) => Number(b.decision === 'approved') - Number(a.decision === 'approved'))
  return [main, other]
})
let request = 0
const refresh = async () => {
  const current = ++request
  try {
    const body = await getJson('./api/ar-glasses')
    if (current !== request) return
    loaded.value = true
    devices.value = body.devices || []
    error.value = ''
  } catch (reason) {
    if (current === request) error.value = $t('config.ar_status_read_failed', { reason: String(reason) })
  }
}

const decide = async (device, decision) => {
  decisionError.value = ''
  savingId.value = device.id
  try {
    await postJson('./api/ar-glasses', { id: device.id, decision })
    emit('updated')
    await refresh()
  } catch (reason) {
    decisionError.value = $t('config.ar_decision_save_failed', {
      reason: String(reason),
    })
  } finally {
    savingId.value = ''
  }
}

onMounted(() => {
  stopPolling = startVisibilityPolling(refresh, 3000)
})

onUnmounted(() => {
  stopPolling?.()
})
</script>

<template>
  <section
    v-if="!props.embedded || visibleDevices.length > 0 || error || decisionError"
    id="ar-glasses"
    class="device-list"
    aria-labelledby="ar-glasses-heading"
  >
    <h2 id="ar-glasses-heading">{{ $t('config.ar_title') }}</h2>
    <div v-if="error || decisionError" class="alert alert-danger" role="alert">{{ decisionError || error }}</div>
    <p v-if="loaded && !groups[0].length && !props.embedded && !showingSessionHint">
      {{ $t('local_monitor_session.connect') }}
    </p>
    <template v-for="(group, index) in groups" :key="index">
      <component v-if="group.length" :is="index && !props.embedded ? 'details' : 'div'">
        <summary v-if="index && !props.embedded">
          {{ $t('local_monitor_session.other_displays') }} ({{ group.length }})
        </summary>
        <article v-for="device in group" :key="device.id" class="device-row">
          <i
            class="fa-solid"
            :class="device.autoDetected || device.decision === 'approved' ? 'fa-glasses' : 'fa-display'"
          ></i>
          <div class="device-name">
            <strong>{{ device.name || $t('config.ar_unknown_display') }}</strong>
            <div class="device-meta">
              <span :class="{ connected: device.connected }">{{
                $t(device.connected ? 'config.ar_connected' : 'config.ar_not_connected')
              }}</span>
              <span v-if="device.decision === 'approved'"> · {{ $t('local_monitor_session.approved') }}</span>
              <span v-else-if="device.autoDetected"> · {{ $t('config.ar_recognized') }}</span>
            </div>
            <details>
              <summary>{{ $t('config.ar_technical_details') }}</summary>
              <code>{{ device.id }}</code>
            </details>
          </div>
          <div class="device-actions" role="group" :aria-label="$t('config.ar_decision_group', { name: device.name })">
            <button
              v-if="device.decision !== 'approved'"
              type="button"
              class="btn btn-apollo-primary"
              :disabled="!!savingId"
              @click="decide(device, 'approved')"
            >
              {{ $t('config.ar_use') }}
            </button>
            <button
              v-if="device.decision !== 'rejected'"
              type="button"
              class="btn btn-apollo-quiet"
              :disabled="!!savingId"
              @click="decide(device, 'rejected')"
            >
              {{ $t('config.ar_ignore') }}
            </button>
          </div>
        </article>
      </component>
    </template>
    <label v-if="!props.embedded && props.config" class="layout-choice">
      <span
        ><strong>{{ $t('config.local_ar_virtual_display_only') }}</strong>
        <span>{{ $t('config.local_ar_virtual_display_only_desc') }}</span></span
      >
      <span class="form-switch"
        ><input
          class="form-check-input"
          type="checkbox"
          :checked="virtualDisplayOnlyEnabled"
          @change="setVirtualDisplayOnly"
      /></span>
    </label>
  </section>
</template>
<style scoped>
.device-list {
  margin-top: 20px;
  padding: 22px 26px;
  background: var(--apollo-surface);
  border: 1px solid var(--apollo-border);
  border-radius: var(--apollo-radius-panel);
}
h2 {
  font-size: var(--apollo-text-emphasis);
  font-weight: 680;
  margin-bottom: 14px;
}
.device-row,
.layout-choice,
.device-actions {
  display: flex;
  gap: 14px;
  align-items: center;
}
.device-row {
  padding: 14px 0;
  flex-wrap: wrap;
}
.device-row + .device-row,
.layout-choice {
  border-top: 1px solid var(--apollo-border);
}
.device-row > i {
  display: grid;
  place-items: center;
  width: 42px;
  height: 42px;
  border-radius: var(--apollo-radius-card);
  color: var(--apollo-accent);
  background: var(--apollo-accent-deep);
}
.device-name {
  min-width: 120px;
  flex: 1;
  overflow-wrap: anywhere;
}
.device-actions {
  gap: 8px;
  flex-wrap: wrap;
}
.device-list summary,
.device-meta,
.layout-choice span span,
p {
  font-size: var(--apollo-text-caption);
  color: var(--apollo-text-secondary);
}
.device-name summary {
  font-size: var(--apollo-text-small);
}
.device-list > details {
  margin-top: 10px;
}
.connected {
  color: var(--apollo-status-ok);
}
.layout-choice {
  cursor: pointer;
  margin-top: 18px;
  padding-top: 20px;
  justify-content: space-between;
}
.layout-choice span span {
  display: block;
  margin-top: 5px;
  max-width: 65ch;
}
.layout-choice .form-switch {
  flex-shrink: 0;
}
@media (max-width: 600px) {
  .device-list {
    padding: 18px;
  }
  .device-actions {
    width: 100%;
  }
}
</style>
