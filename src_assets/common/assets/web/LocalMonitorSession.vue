<script setup>
import { computed, inject, onMounted, onUnmounted, ref, shallowRef } from 'vue'
import DepthPad from './DepthPad.vue'
import DisplayArt from './DisplayArt.vue'
import { getJson, postJson } from './api'
import { latestValueSender } from './latest-value'

const $t = inject('i18n').t

// inventory: also read the host's monitors and serial ports, on the first read and on a forced
// refresh only. The periodic read asks for session state alone, which costs the host nothing.
const props = defineProps({
  pendingRestart: Boolean,
  draftSurface: String,
  canStart: { type: Boolean, default: true },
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
const changingSurface = computed(() => props.draftSurface && props.draftSurface !== status.value?.surface)
const inSession = computed(() => status.value?.requested || status.value?.active)
const visible = computed(
  () =>
    inSession.value ||
    error.value ||
    (status.value && !changingSurface.value && (status.value.enabled || !props.inventory)),
)
const controlsDisabled = computed(() => Boolean(error.value || changingSurface.value || busy.value))
const disconnected = computed(() => status.value?.surface === 'ar_glasses' && status.value.available === false)
const surfaceName = computed(() =>
  status.value?.surface === 'ar_glasses'
    ? $t('local_monitor_session.surface_ar_glasses')
    : status.value?.surface === 'shutter_monitor'
      ? $t('local_monitor_session.surface_shutter_monitor')
      : $t('local_monitor_session.surface_off'),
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
    readAgain = true
    inventoryWanted = inventoryWanted || (force && props.inventory)
    return
  }
  reading = true
  const withInventory = inventoryWanted || (force && props.inventory)
  inventoryWanted = false
  const positionSetBefore = positionSets
  try {
    const body = await getJson(withInventory ? './api/local-monitor?inventory=1' : './api/local-monitor')
    // A read that was under way while the pad moved may carry the earlier one.
    if (positionSets !== positionSetBefore && status.value?.surface === body.surface && status.value) {
      body.strength = status.value.strength
      body.zero_adjustment = status.value.zero_adjustment
      body.volume_percent = status.value.volume_percent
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
    if (readAgain && !unmounted) {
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
  const brisk = props.inventory || status.value?.enabled || error.value
  refreshTimer = window.setTimeout(
    async () => {
      if (!document.hidden) await refresh()
      schedule()
    },
    brisk ? 2000 : 15000,
  )
}
// Host 3D converts the desktop. Game 3D takes native or text-game depth. Each local display keeps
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
// Keep the grip under the pointer while the previous request is in flight.
const limits = computed(() => ({
  strength_min: status.value?.strength_min ?? 1.5,
  strength_max: status.value?.strength_max ?? 3.5,
  zero_adjustment_min: status.value?.zero_adjustment_min ?? -0.2,
  zero_adjustment_max: status.value?.zero_adjustment_max ?? 0.8,
}))
const home = computed(() => ({
  strength: status.value?.strength_default ?? 2,
  zero_adjustment: status.value?.zero_adjustment_default ?? 0,
  volume_percent: 100,
}))
const volumeMax = computed(() => status.value?.volume_max ?? 350)
const pending = shallowRef(null)
const position = computed(
  () =>
    pending.value ?? {
      strength: status.value?.strength ?? home.value.strength,
      zero_adjustment: status.value?.zero_adjustment ?? home.value.zero_adjustment,
      volume_percent: status.value?.volume_control ? status.value.volume_percent : 100,
    },
)
const isDefault = computed(
  () =>
    position.value.strength === home.value.strength &&
    position.value.zero_adjustment === home.value.zero_adjustment &&
    position.value.volume_percent === home.value.volume_percent,
)
// A side view of the screen, mountains and foreground figure, matching XrDepthPad.
const span = computed(() => 30 * position.value.strength)
const subject = computed(
  () => 138 + span.value * 0.2 + (status.value?.volume_control ? 105 : span.value) * position.value.zero_adjustment,
)
let positionSets = 0
const sendPosition = latestValueSender(async next => {
  const { strength, zero_adjustment } = next
  if (status.value.position_control) {
    const payload = { action: 'position', strength, zero_adjustment }
    if (status.value.volume_control) payload.volume_percent = next.volume_percent
    const reply = await postJson('./api/local-monitor', payload)
    positionSets++
    status.value = {
      ...status.value,
      strength: reply.strength,
      zero_adjustment: reply.zero_adjustment,
      volume_percent: reply.volume_percent,
    }
    return
  }
  // A previously installed host may only support single-axis requests.
  if (status.value.strength !== strength) {
    const reply = await postJson('./api/local-monitor', { action: 'strength', strength })
    positionSets++
    status.value = { ...status.value, strength: reply.strength }
  }
  if (status.value.zero_adjustment !== zero_adjustment) {
    const reply = await postJson('./api/local-monitor', { action: 'zero_adjustment', zero_adjustment })
    positionSets++
    status.value = { ...status.value, zero_adjustment: reply.zero_adjustment }
  }
}, 22)
const movePosition = async change => {
  // Merge into the latest gesture, including any edit waiting for its reply.
  const next = { ...position.value, ...change }
  if (
    controlsDisabled.value ||
    (position.value.strength === next.strength &&
      position.value.zero_adjustment === next.zero_adjustment &&
      position.value.volume_percent === next.volume_percent)
  )
    return
  actionError.value = ''
  pending.value = next
  try {
    await sendPosition(next)
  } catch (reason) {
    actionError.value = $t('local_monitor_session.strength_failed', { error: String(reason) })
  } finally {
    if (pending.value === next) pending.value = null
  }
}
const control = async action => {
  busy.value = action
  actionError.value = ''
  try {
    const reply = await postJson('./api/local-monitor', { action })
    if (typeof reply.requested === 'boolean') status.value = { ...status.value, requested: reply.requested }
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
  <section v-if="visible" class="monitor-session" data-live-controls aria-labelledby="monitor-session-heading">
    <div class="scene">
      <DisplayArt v-if="status?.enabled" :monitor="status.surface === 'shutter_monitor'" />
      <div class="scene-copy">
        <div class="scene-meta">
          <span>{{ $t('config.local_display_surface') }}</span>
          <span v-if="status?.enabled" class="session-tag" :class="{ live: status.active && !error }" role="status">
            <i></i>{{ label }}
          </span>
        </div>
        <h2 id="monitor-session-heading">{{ status?.enabled ? surfaceName : $t('config.local_display_off') }}</h2>
        <p v-if="!error && status?.requested && !status.active">
          {{
            $t(
              status.surface === 'ar_glasses'
                ? 'local_monitor_session.waiting_ar_glasses'
                : 'local_monitor_session.waiting_shutter_monitor',
            )
          }}
        </p>
        <p v-else-if="!inSession && disconnected">{{ $t('local_monitor_session.connect') }}</p>
        <p v-else-if="!status?.enabled && !error">{{ $t('local_monitor_session.intro_none') }}</p>
        <div class="scene-actions">
          <button
            v-if="inSession"
            type="button"
            class="scene-action"
            :disabled="Boolean(busy)"
            @click="control('stop')"
          >
            <i class="fa-solid fa-stop"></i
            >{{ busy === 'stop' ? $t('local_monitor_session.returning') : $t('local_monitor_session.return_2d') }}
          </button>
          <button
            v-else-if="status?.enabled"
            type="button"
            class="scene-action"
            :disabled="controlsDisabled || !canStart || disconnected"
            @click="control('start')"
          >
            <i class="fa-solid fa-play"></i
            >{{ busy === 'start' ? $t('local_monitor_session.starting') : $t('local_monitor_session.start_3d') }}
          </button>
          <a v-if="!inventory" class="scene-link" href="./config#local-display"
            ><i class="fa-solid fa-sliders"></i>{{ $t('local_monitor_session.settings_link') }}</a
          >
          <button v-if="error" class="scene-link" type="button" @click="refresh(true)">
            {{ $t('index.refresh') }}
          </button>
        </div>
      </div>
    </div>
    <div v-if="error || actionError || status?.error" class="session-message text-danger" role="alert">
      {{ actionError || error || $t('local_monitor_session.stopped_error', { error: status.error }) }}
    </div>
    <p v-if="pendingRestart && !changingSurface" class="session-message" role="status">
      {{ $t('local_monitor_session.restart_required') }}
    </p>
    <template v-if="status?.enabled && !changingSurface">
      <div class="controls-grid" :class="{ 'has-volume': status.volume_control }">
        <div class="adjust">
          <span id="source-label" class="adjust-label">{{ $t('local_monitor_session.source_label') }}</span>
          <div class="source-switch" role="group" aria-labelledby="source-label">
            <button
              v-for="source in ['host', 'game']"
              :key="source"
              type="button"
              :aria-pressed="status.source === source"
              :disabled="Boolean(sourceBusy) || controlsDisabled"
              @click="chooseSource(source)"
            >
              <i class="fa-solid" :class="source === 'host' ? 'fa-cube' : 'fa-gamepad'"></i>
              {{ source === 'host' ? 'Host 3D' : 'Game 3D' }}
            </button>
          </div>
        </div>

        <div class="pad-summary">
          <div class="coordinates">
            <div>
              <label for="monitor-session-strength">{{ $t('local_monitor_session.strength_label') }}</label>
              <output id="monitor-session-strength">{{ position.strength.toFixed(2) }}</output>
            </div>
            <div>
              <label for="monitor-session-placement">{{ $t('local_monitor_session.placement_label') }}</label>
              <output id="monitor-session-placement">{{
                (position.zero_adjustment > 0 ? '+' : '') + position.zero_adjustment.toFixed(2)
              }}</output>
            </div>
            <button
              type="button"
              class="btn btn-apollo-quiet"
              :disabled="controlsDisabled || isDefault"
              @click="movePosition(home)"
            >
              <i class="fa-solid fa-arrow-rotate-left"></i>{{ $t('local_monitor_session.strength_default') }}
            </button>
          </div>
          <svg class="side-view" viewBox="0 0 300 83" aria-hidden="true">
            <path d="M6 78H294 M138 25V78" stroke="currentColor" stroke-dasharray="3 3" />
            <text x="138" y="15" text-anchor="middle">{{ $t('local_monitor_session.screen') }}</text>
            <text x="297" y="54" text-anchor="end">{{ $t('local_monitor_session.viewer') }}</text>
            <g :transform="'translate(' + (subject - span) + ',78)'">
              <path
                d="M-27 0L-6 -32L5 -16L13 -24L28 0Z"
                fill="var(--apollo-accent-deep)"
                stroke="currentColor"
                stroke-linejoin="round"
                stroke-width="1.6"
              />
              <path d="M-13 -21L-6 -32L2 -20L-4 -22L-8 -19Z" fill="currentColor" />
            </g>
            <g :transform="'translate(' + subject + ',78)'" color="var(--apollo-accent)">
              <circle cy="-39" r="5" fill="currentColor" />
              <path
                d="M0 -29V-15M-9 -19L0 -29L9 -19M-8 -2L0 -15L8 -2"
                stroke="currentColor"
                stroke-width="4"
                fill="none"
                stroke-linecap="round"
                stroke-linejoin="round"
              />
            </g>
          </svg>
        </div>
        <DepthPad
          :position="position"
          :home="home"
          :limits="limits"
          :disabled="controlsDisabled"
          @move="movePosition"
        />
        <div v-if="status.volume_control" class="volume-control">
          <label for="monitor-session-volume">{{ $t('local_monitor_session.volume_label') }}</label>
          <button
            type="button"
            class="btn btn-apollo-quiet"
            :disabled="controlsDisabled || !position.volume_percent"
            :aria-label="$t('local_monitor_session.volume_label') + ' −5%'"
            @click="movePosition({ volume_percent: Math.max(0, position.volume_percent - 5) })"
          >
            −
          </button>
          <input
            id="monitor-session-volume"
            type="range"
            min="0"
            :max="volumeMax"
            step="5"
            :value="position.volume_percent"
            :disabled="controlsDisabled"
            :aria-valuetext="position.volume_percent + '%'"
            @input="movePosition({ volume_percent: $event.target.valueAsNumber })"
          />
          <output for="monitor-session-volume">{{ position.volume_percent }}%</output>
          <button
            type="button"
            class="btn btn-apollo-quiet"
            :disabled="controlsDisabled || position.volume_percent >= volumeMax"
            :aria-label="$t('local_monitor_session.volume_label') + ' +5%'"
            @click="movePosition({ volume_percent: Math.min(volumeMax, position.volume_percent + 5) })"
          >
            +
          </button>
        </div>
      </div>
      <details class="control-help">
        <summary><i class="fa-regular fa-circle-question"></i> {{ $t('local_monitor_session.help') }}</summary>
        <p>
          {{
            $t(
              status.source === 'game'
                ? 'local_monitor_session.source_game_desc'
                : 'local_monitor_session.source_host_desc',
            )
          }}
        </p>
        <p>
          {{
            $t(
              status.source === 'game'
                ? 'local_monitor_session.strength_game_desc'
                : 'local_monitor_session.strength_desc',
            )
          }}
        </p>
        <p>{{ $t('local_monitor_session.placement_desc') }}</p>
        <p v-if="status.volume_control">{{ $t('local_monitor_session.volume_desc') }}</p>
        <i18n-t keypath="local_monitor_session.shortcuts" tag="p">
          <template #toggle><kbd>Ctrl</kbd> + <kbd>Alt</kbd> + <kbd>Shift</kbd> + <kbd>3</kbd></template>
          <template #stop><kbd>Ctrl</kbd> + <kbd>Alt</kbd> + <kbd>Shift</kbd> + <kbd>0</kbd></template>
        </i18n-t>
      </details>
    </template>
  </section>
</template>

<style scoped>
.monitor-session {
  container-type: inline-size;
  background: var(--apollo-surface);
  border: 1px solid var(--apollo-border);
  border-radius: var(--apollo-radius-panel);
  overflow: hidden;
  box-shadow: var(--apollo-shadow-card);
}
.scene {
  position: relative;
  isolation: isolate;
  display: flex;
  align-items: center;
  min-height: clamp(218px, 24cqw, 275px);
  color: var(--apollo-scene-text);
  background: var(--apollo-scene-background);
}
.display-art {
  position: absolute;
  right: 0;
  width: 61%;
  mask-image: linear-gradient(to right, transparent, black 20%);
  height: 100%;
  z-index: -1;
  pointer-events: none;
}
.scene-copy {
  padding: clamp(22px, 3.8cqw, 48px);
  max-width: 57%;
}
.scene-meta,
.scene-actions,
.session-tag,
.scene-action,
.scene-link,
.adjust-label {
  display: flex;
  align-items: center;
  gap: 10px;
  flex-wrap: wrap;
}
.scene-meta {
  font-size: var(--apollo-text-small);
  color: var(--apollo-scene-kicker);
  font-weight: 650;
  letter-spacing: 0.12em;
  text-transform: uppercase;
  gap: 16px;
}
.session-tag {
  color: var(--apollo-scene-status);
  border-radius: var(--apollo-radius-pill);
  padding: 4px 10px;
  background: var(--apollo-scene-overlay);
  border: 1px solid var(--apollo-scene-border);
  letter-spacing: 0;
  text-transform: none;
  font-size: var(--apollo-text-small);
  gap: 7px;
}
.session-tag i {
  width: 6px;
  height: 6px;
  border-radius: 50%;
  background: currentColor;
}
.session-tag.live {
  color: var(--apollo-scene-live);
}
.scene-copy h2 {
  font-size: var(--apollo-text-scene);
  letter-spacing: -0.046em;
  line-height: 1.12;
  margin: 13px 0 0;
  font-weight: 660;
  text-wrap: balance;
}
.scene-copy p {
  margin: 10px 0 0;
  color: var(--apollo-scene-secondary);
  font-size: var(--apollo-text-caption);
}
.scene-actions {
  margin-top: 24px;
  gap: 18px;
}
.scene-action,
.scene-link {
  font-size: var(--apollo-text-caption);
  font-weight: 650;
  text-decoration: none;
  min-height: 43px;
  border: 0;
  background: none;
  padding: 0;
  color: var(--apollo-scene-link);
}
.scene-action {
  background: var(--apollo-scene-action);
  color: var(--apollo-scene-ink);
  border-radius: var(--apollo-radius-control);
  padding: 0 22px;
}
.scene-action:hover {
  background: var(--apollo-scene-hover);
}
.scene-link:hover {
  color: var(--apollo-scene-action);
}
.scene-action:disabled {
  opacity: 0.58;
}
.scene-actions i {
  font-size: var(--apollo-text-small);
}
.volume-control {
  display: grid;
  align-items: center;
  grid-template-columns: auto auto minmax(0, 1fr) 5ch auto;
  gap: clamp(6px, 1.5cqw, 16px);
  margin: 0;
  font-weight: 600;
}
.volume-control output {
  text-align: right;
  font-variant-numeric: tabular-nums;
}
.volume-control input {
  width: 100%;
  min-width: 0;
  height: 40px;
  cursor: pointer;
  touch-action: pan-y;
  accent-color: var(--apollo-accent);
}
.volume-control button {
  min-width: 40px;
  min-height: 40px;
}
@container (max-width: 465px) {
  .volume-control {
    grid-template-columns: auto minmax(0, 1fr) 5ch auto;
  }
  .volume-control label {
    grid-column: 1 / -1;
  }
}
.controls-grid {
  display: grid;
  grid-template-columns: minmax(270px, 0.85fr) 1.25fr;
  grid-template-rows: auto 1fr;
  gap: 20px clamp(18px, 3.5cqw, 48px);
  padding: 24px 3.5cqw 16px;
}
@container (min-width: 840px) {
  .controls-grid.has-volume {
    grid-template-columns: minmax(270px, 0.92fr) minmax(312px, 1.18fr) clamp(96px, 11cqw, 132px);
    column-gap: clamp(14px, 2cqw, 28px);
  }
  .volume-control {
    grid-column: 3;
    grid-row: 1 / 3;
    grid-template-columns: 1fr;
    grid-template-rows: auto 40px minmax(116px, 1fr) 40px auto;
    place-items: center;
    gap: 5px;
    border: 1px solid var(--apollo-border);
    border-radius: var(--apollo-radius-panel);
    padding: 14px 4px;
  }
  .volume-control button:last-child {
    grid-row: 2;
  }
  .volume-control button:first-of-type {
    grid-row: 4;
  }
  .volume-control input {
    writing-mode: vertical-lr;
    direction: rtl;
    touch-action: pan-x;
    width: 48px;
    height: 100%;
    min-height: 0;
    grid-row: 3;
  }
  .volume-control output {
    text-align: center;
    color: var(--apollo-accent);
    font-size: var(--apollo-text-emphasis, 1.15rem);
  }
}
@container (max-width: 839.99px) {
  .volume-control {
    grid-column: 1 / -1;
  }
}
.depth-pad {
  grid-column: 2;
  grid-row: 1/3;
}
.adjust {
  display: grid;
  grid-template-rows: auto 40px;
  gap: 9px;
}
.adjust-label,
.coordinates label {
  font-size: var(--apollo-text-caption);
  font-weight: 600;
}
.coordinates {
  display: flex;
  align-items: center;
  justify-content: space-between;
  gap: 10px;
  flex-wrap: wrap;
}
.coordinates output {
  display: block;
  font-size: var(--apollo-text-title);
  line-height: 1.25;
  letter-spacing: -0.03em;
  font-weight: 640;
  font-variant-numeric: tabular-nums;
  color: var(--apollo-accent);
}
.coordinates button {
  padding: 6px 10px;
}
.side-view {
  width: 100%;
  height: 96px;
  margin-top: 10px;
  color: var(--apollo-text-secondary);
}
.side-view text {
  fill: currentColor;
  font-size: var(--apollo-text-small);
  font-weight: 600;
}
.source-switch {
  display: flex;
  padding: 3px;
  background: var(--apollo-surface-sunken);
  border-radius: var(--apollo-radius-control);
  gap: 3px;
}
.source-switch button {
  border: 1px solid transparent;
  border-radius: var(--apollo-radius-control);
  background: none;
  color: var(--apollo-text-secondary);
  flex: 1;
  font-size: var(--apollo-text-caption);
  font-weight: 600;
  white-space: nowrap;
}
.source-switch button[aria-pressed='true'] {
  background: var(--apollo-surface-raised);
  border-color: var(--apollo-border);
  color: var(--apollo-accent);
  box-shadow: var(--apollo-shadow-control);
}
.source-switch i {
  margin-right: 4px;
}
.control-help {
  padding: 0 3.5cqw 16px;
  font-size: var(--apollo-text-small);
  color: var(--apollo-text-secondary);
}
.control-help summary {
  list-style: none;
  width: fit-content;
  padding: 4px 0;
}
.control-help summary i {
  margin-right: 5px;
}
.control-help summary:hover {
  color: var(--apollo-accent);
}
.control-help p {
  margin: 10px 0;
}
.session-message {
  padding: 15px 3.5cqw 0;
  font-size: var(--apollo-text-caption);
  margin: 0;
}
@container (max-width:760px) {
  .controls-grid {
    grid-template-columns: 1fr;
    grid-template-rows: auto;
    gap: 16px;
    padding: 17px 22px;
  }
  .depth-pad {
    grid-column: 1;
    grid-row: 3;
  }
  .side-view {
    height: 73px;
  }
  .control-help {
    padding: 0 22px 16px;
  }
  .scene-copy {
    max-width: 66%;
  }
  .display-art {
    width: 54%;
    right: -4%;
  }
}
@container (max-width:540px) {
  .scene-copy {
    max-width: 100%;
    padding: 18px;
  }
  .scene {
    min-height: 172px;
  }
  .scene-copy h2 {
    max-width: 62%;
    font-size: var(--apollo-text-display);
  }
  .scene-copy p {
    max-width: 63%;
  }
  .display-art {
    width: 55%;
    right: -2%;
    top: 8%;
    height: 66%;
  }
  .scene-actions {
    gap: 14px;
    margin-top: 18px;
  }
  .scene-action,
  .scene-link {
    font-size: var(--apollo-text-small);
  }
  .scene-action {
    padding: 0 15px;
  }
  .controls-grid {
    grid-template-columns: 1fr;
    gap: 10px;
    padding: 16px 20px 8px;
  }
  .coordinates button {
    font-size: var(--apollo-text-small);
    padding: 4px 7px;
  }
  .control-help {
    padding: 0 20px 14px;
  }
}
</style>
