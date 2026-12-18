<script setup>
import { computed, inject, onMounted, onUnmounted, ref } from 'vue'
import { getJson, postJson } from './api'
import { latestValueSender } from './latest-value'

const $t = inject('i18n').t

// inventory: also read the host's monitors and serial ports, on the first read and on a forced
// refresh only. The periodic read asks for session state alone, which costs the host nothing.
const props = defineProps({
  canStart: { type: Boolean, default: true },
  showWhenDisabled: { type: Boolean, default: false },
  inventory: { type: Boolean, default: false },
})
const emit = defineEmits(['status'])
const status = ref(null)
const error = ref('')
const actionError = ref('')
const busy = ref('')
let refreshTimer = null
let reading = false
let readAgain = false
let unmounted = false
let inventoryWanted = props.inventory
// On the home page the control appears only when the chosen surface can be used now: a configured
// monitor, or approved AR glasses that are connected.
const visible = computed(
  () =>
    props.showWhenDisabled ||
    (status.value?.enabled && status.value?.available) ||
    status.value?.requested ||
    status.value?.active ||
    status.value?.error,
)
const surfaceName = computed(() =>
  status.value?.surface === 'ar_glasses'
    ? $t('local_monitor_session.surface_ar_glasses')
    : status.value?.surface === 'shutter_monitor'
      ? $t('local_monitor_session.surface_shutter_monitor')
      : $t('local_monitor_session.surface_off'),
)
const introduction = computed(() =>
  status.value?.surface === 'ar_glasses'
    ? $t('local_monitor_session.intro_ar_glasses')
    : status.value?.surface === 'shutter_monitor'
      ? $t('local_monitor_session.intro_shutter_monitor')
      : $t('local_monitor_session.intro_none'),
)
const label = computed(() =>
  error.value
    ? $t('local_monitor_session.status_unavailable')
    : status.value?.error
      ? $t('local_monitor_session.status_stopped')
      : status.value?.active
        ? $t('local_monitor_session.status_presenting')
        : status.value?.requested
          ? $t('local_monitor_session.status_starting')
          : $t('local_monitor_session.status_2d_desktop'),
)
const refresh = async (force = false) => {
  if (reading) {
    // A read already in flight may predate an action; make sure one more follows it.
    readAgain = readAgain || force
    inventoryWanted = inventoryWanted || (force && props.inventory)
    return
  }
  reading = true
  const withInventory = inventoryWanted || (force && props.inventory)
  inventoryWanted = false
  const strengthSetBefore = strengthSets
  try {
    const body = await getJson(withInventory ? './api/local-monitor?inventory=1' : './api/local-monitor')
    // A read that was under way while a slider set its value may carry the earlier one.
    if (strengthSets !== strengthSetBefore && status.value) {
      body.strength = status.value.strength
      body.zero_adjustment = status.value.zero_adjustment
    }
    // A state-only reply keeps the monitors and ports from the last inventory read.
    status.value =
      body.devices === undefined && status.value
        ? { ...body, devices: status.value.devices, ports: status.value.ports }
        : body
    emit('status', status.value)
    error.value = ''
  } catch (reason) {
    inventoryWanted = inventoryWanted || withInventory
    error.value = $t('local_monitor_session.read_failed', {
      error: String(reason),
    })
  } finally {
    reading = false
    if (readAgain) {
      readAgain = false
      await refresh()
    }
  }
}
// 3D can start, stop or fail outside this page: the shortcut, the tray, a lock screen, a remote
// session. Read the session state briskly while that matters, slowly otherwise, and not at all
// while the page is hidden.
const schedule = () => {
  if (unmounted) return
  const brisk = props.showWhenDisabled || status.value?.requested || status.value?.active
  refreshTimer = window.setTimeout(
    async () => {
      if (!document.hidden) await refresh()
      schedule()
    },
    brisk ? 2000 : 15000,
  )
}
// Host 3D converts the desktop; Game 3D shows the game's own stereo. Each local display keeps
// its own choice, and switching takes effect at once, also while 3D is running.
const sourceBusy = ref('')
const chooseSource = async source => {
  if (status.value?.source === source || sourceBusy.value) return
  sourceBusy.value = source
  actionError.value = ''
  try {
    await postJson('./api/local-monitor', { action: 'source', source })
    await refresh(true)
  } catch (reason) {
    actionError.value = $t('local_monitor_session.source_failed', {
      error: String(reason),
    })
  } finally {
    sourceBusy.value = ''
  }
}
// Each local display keeps its own 3D strength, for either source: Host 3D's own, or what the
// game's is scaled by. The slider applies while it moves, also while 3D is running: one request
// at a time, ending on the newest position.
const strengthMoved = ref(null)
let strengthSets = 0
const defaultStrength = computed(() => status.value?.strength_default ?? 2.0)
const strengthShown = computed(() => Number(strengthMoved.value ?? status.value?.strength ?? defaultStrength.value))
const sendStrength = latestValueSender(async strength => {
  const reply = await postJson('./api/local-monitor', {
    action: 'strength',
    strength,
  })
  strengthSets += 1
  status.value = { ...status.value, strength: reply.strength }
})
const moveStrength = async strength => {
  strengthMoved.value = Number(strength)
  try {
    await sendStrength(strengthMoved.value)
  } catch (reason) {
    actionError.value = $t('local_monitor_session.strength_failed', {
      error: String(reason),
    })
  } finally {
    // Nothing is left to send, so the host's value is the one to show.
    strengthMoved.value = null
  }
}
// Each local display also keeps its own Closer/Farther placement, sent the same way.
const placementMoved = ref(null)
const defaultPlacement = computed(() => status.value?.zero_adjustment_default ?? 0)
const placementShown = computed(() =>
  Number(placementMoved.value ?? status.value?.zero_adjustment ?? defaultPlacement.value),
)
const sendPlacement = latestValueSender(async zero_adjustment => {
  const reply = await postJson('./api/local-monitor', {
    action: 'zero_adjustment',
    zero_adjustment,
  })
  strengthSets += 1
  status.value = { ...status.value, zero_adjustment: reply.zero_adjustment }
})
const movePlacement = async placement => {
  placementMoved.value = Number(placement)
  try {
    await sendPlacement(placementMoved.value)
  } catch (reason) {
    actionError.value = $t('local_monitor_session.placement_failed', {
      error: String(reason),
    })
  } finally {
    placementMoved.value = null
  }
}
const control = async action => {
  busy.value = action
  actionError.value = ''
  try {
    await postJson('./api/local-monitor', { action })
    await refresh(true)
  } catch (reason) {
    actionError.value =
      action === 'start'
        ? $t('local_monitor_session.start_failed', { error: String(reason) })
        : $t('local_monitor_session.stop_failed', { error: String(reason) })
  } finally {
    busy.value = ''
  }
}
onMounted(async () => {
  await refresh()
  schedule()
})
onUnmounted(() => {
  unmounted = true
  window.clearTimeout(refreshTimer)
})
defineExpose({ refresh })
</script>

<template>
  <section v-if="visible" class="monitor-session" aria-labelledby="monitor-session-heading">
    <div class="monitor-session-title">
      <div>
        <h3 id="monitor-session-heading">
          <i
            class="fa-solid"
            :class="status?.surface === 'ar_glasses' ? 'fa-glasses' : 'fa-display'"
            aria-hidden="true"
          ></i>
          {{ $t('local_monitor_session.heading', { surface: surfaceName }) }}
        </h3>
        <p>{{ introduction }}</p>
      </div>
      <span
        class="badge"
        :class="status?.error ? 'text-bg-danger' : status?.active && !error ? 'text-bg-success' : 'text-bg-secondary'"
        role="status"
        >{{ label }}</span
      >
    </div>
    <p v-if="error" class="text-danger" role="alert">{{ error }}</p>
    <p v-if="actionError" class="text-danger" role="alert">{{ actionError }}</p>
    <p v-if="status?.error && !actionError" class="text-danger" role="alert">
      {{ $t('local_monitor_session.stopped_error', { error: status.error }) }}
    </p>
    <p v-if="!error && !status?.error && status?.requested && !status?.active" class="text-body-secondary">
      {{
        status?.surface === 'ar_glasses'
          ? $t('local_monitor_session.waiting_ar_glasses')
          : $t('local_monitor_session.waiting_shutter_monitor')
      }}
    </p>
    <p v-if="!props.canStart" class="text-body-secondary">
      {{ $t('local_monitor_session.restart_required') }}
    </p>
    <div
      v-if="status?.enabled"
      class="monitor-session-source"
      role="group"
      :aria-label="$t('local_monitor_session.source_label')"
    >
      <span>{{ $t('local_monitor_session.source_label') }}</span>
      <div class="btn-group" role="group">
        <button
          type="button"
          class="btn btn-sm"
          :class="status?.source === 'host' ? 'btn-apollo-primary' : 'btn-outline-secondary'"
          :aria-pressed="status?.source === 'host'"
          :disabled="Boolean(sourceBusy) || Boolean(error)"
          @click="chooseSource('host')"
        >
          Host 3D
        </button>
        <button
          type="button"
          class="btn btn-sm"
          :class="status?.source === 'game' ? 'btn-apollo-primary' : 'btn-outline-secondary'"
          :aria-pressed="status?.source === 'game'"
          :disabled="Boolean(sourceBusy) || Boolean(error)"
          @click="chooseSource('game')"
        >
          Game 3D
        </button>
      </div>
      <small>{{
        status?.source === 'game'
          ? $t('local_monitor_session.source_game_desc')
          : $t('local_monitor_session.source_host_desc')
      }}</small>
    </div>
    <div v-if="status?.enabled" class="monitor-session-strength">
      <label for="monitor-session-strength">{{ $t('local_monitor_session.strength_label') }}</label>
      <input
        id="monitor-session-strength"
        type="range"
        class="form-range"
        :min="status?.strength_min ?? 1.5"
        :max="status?.strength_max ?? 3.5"
        step="0.05"
        :value="strengthShown"
        :disabled="Boolean(error)"
        @input="moveStrength($event.target.value)"
      />
      <output for="monitor-session-strength">{{ strengthShown.toFixed(2) }}</output>
      <button
        type="button"
        class="btn btn-outline-secondary"
        :disabled="Boolean(error) || strengthShown === defaultStrength"
        @click="moveStrength(defaultStrength)"
      >
        {{ $t('local_monitor_session.strength_default') }}
      </button>
      <small>{{
        status?.source === 'game'
          ? $t('local_monitor_session.strength_game_desc')
          : $t('local_monitor_session.strength_desc')
      }}</small>
    </div>
    <div v-if="status?.enabled" class="monitor-session-strength">
      <label for="monitor-session-placement">{{ $t('local_monitor_session.placement_label') }}</label>
      <input
        id="monitor-session-placement"
        type="range"
        class="form-range"
        :min="status?.zero_adjustment_min ?? -0.2"
        :max="status?.zero_adjustment_max ?? 0.8"
        step="0.01"
        :value="placementShown"
        :disabled="Boolean(error)"
        @input="movePlacement($event.target.value)"
      />
      <output for="monitor-session-placement">{{ (placementShown > 0 ? '+' : '') + placementShown.toFixed(2) }}</output>
      <button
        type="button"
        class="btn btn-outline-secondary"
        :disabled="Boolean(error) || placementShown === defaultPlacement"
        @click="movePlacement(defaultPlacement)"
      >
        {{ $t('local_monitor_session.strength_default') }}
      </button>
      <small>{{ $t('local_monitor_session.placement_desc') }}</small>
    </div>
    <div class="monitor-session-actions">
      <button
        type="button"
        class="btn btn-apollo-primary"
        :disabled="Boolean(busy) || !status?.enabled || status?.requested || !props.canStart || Boolean(error)"
        @click="control('start')"
      >
        {{ busy === 'start' ? $t('local_monitor_session.starting') : $t('local_monitor_session.start_3d') }}
      </button>
      <button
        type="button"
        class="btn btn-outline-secondary"
        :disabled="Boolean(busy) || (!status?.requested && !status?.active)"
        @click="control('stop')"
      >
        {{ busy === 'stop' ? $t('local_monitor_session.returning') : $t('local_monitor_session.return_2d') }}
      </button>
      <a href="./config#local-display">{{ $t('local_monitor_session.settings_link') }}</a>
    </div>
    <i18n-t keypath="local_monitor_session.shortcuts" tag="p" class="monitor-session-shortcuts">
      <template #toggle><kbd>Ctrl</kbd> + <kbd>Alt</kbd> + <kbd>Shift</kbd> + <kbd>3</kbd></template>
      <template #stop><kbd>Ctrl</kbd> + <kbd>Alt</kbd> + <kbd>Shift</kbd> + <kbd>0</kbd></template>
    </i18n-t>
  </section>
</template>

<style scoped>
.monitor-session {
  border: 1px solid var(--apollo-border);
  border-radius: var(--apollo-radius-card);
  margin: 1.25rem 0;
  padding: 1.25rem;
}
.monitor-session-title {
  align-items: start;
  display: flex;
  gap: 1rem;
  justify-content: space-between;
}
.monitor-session-title h3 {
  font-size: var(--apollo-text-emphasis);
  font-weight: 650;
}
.monitor-session-title h3 i {
  margin-right: 0.5rem;
}
.monitor-session-title p {
  color: var(--bs-secondary-color);
  max-width: 42rem;
}
.monitor-session-title .badge {
  flex-shrink: 0;
}
.monitor-session-source {
  align-items: center;
  display: flex;
  flex-wrap: wrap;
  gap: 0.75rem;
  margin-bottom: 1rem;
}
.monitor-session-source > span {
  font-weight: 650;
}
.monitor-session-source small {
  color: var(--bs-secondary-color);
  flex-basis: 100%;
}
.monitor-session-strength {
  align-items: center;
  display: flex;
  flex-wrap: wrap;
  gap: 0.75rem;
  margin-bottom: 1rem;
}
.monitor-session-strength label {
  font-weight: 650;
}
.monitor-session-strength input {
  flex: 1 1 12rem;
  max-width: 20rem;
}
.monitor-session-strength output {
  font-variant-numeric: tabular-nums;
  min-width: 3rem;
}
.monitor-session-strength small {
  color: var(--bs-secondary-color);
  flex-basis: 100%;
}
.monitor-session-actions {
  align-items: center;
  display: flex;
  flex-wrap: wrap;
  gap: 0.75rem;
}
.monitor-session-actions a {
  font-size: var(--apollo-text-caption);
}
.monitor-session-shortcuts {
  color: var(--bs-secondary-color);
  font-size: var(--apollo-text-caption);
  margin: 1rem 0 0;
}
@media (max-width: 600px) {
  .monitor-session-title {
    flex-direction: column;
  }
  .monitor-session-title .badge {
    margin-bottom: 1rem;
  }
}
</style>
