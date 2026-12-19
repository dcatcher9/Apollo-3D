<script setup>
import { computed, inject, ref, watch } from 'vue'
import {
  localDisplayNeedsRestart,
  rememberLocalMonitorDevices,
  rememberLocalMonitorTimingLimits,
  validateLocalMonitorConfig,
} from '../local-monitor-config'
import LocalMonitorSession from '../../LocalMonitorSession.vue'
import ArGlasses from './ArGlasses.vue'
import LocalMonitor from './LocalMonitor.vue'

const props = defineProps({
  config: { type: Object, required: true },
  settingsChanged: { type: Boolean, default: false },
})
const $t = inject('i18n').t
// A remote session is always the remote device. This page chooses the one surface on this PC.
const surfaces = [
  {
    value: 'off',
    icon: 'fa-solid fa-ban',
    nameKey: 'config.local_display_off',
  },
  {
    value: 'ar_glasses',
    icon: 'fa-solid fa-glasses',
    nameKey: 'config.local_display_ar_glasses',
  },
  {
    value: 'shutter_monitor',
    icon: 'fa-solid fa-display',
    nameKey: 'config.local_display_shutter_monitor',
  },
]
const status = ref(null)
const session = ref(null)
// What the host process is running with. Saving without restarting changes the file this form
// was loaded from, but Start uses the running settings.
const emit = defineEmits(['pending'])
const runningDiffers = computed(() =>
  localDisplayNeedsRestart(props.config, status.value?.running, props.settingsChanged),
)
watch(runningDiffers, value => emit('pending', value), { immediate: true })
const validation = computed(() => {
  // Re-evaluate when the host reports new monitor rates or timing limits.
  void status.value
  return validateLocalMonitorConfig(props.config)
})
const missingMonitor = computed(
  () =>
    props.config.local_display_surface === 'shutter_monitor' &&
    props.config.local_monitor_display_id &&
    status.value?.devices &&
    !status.value.devices.some(device => device.id === props.config.local_monitor_display_id),
)
const canStart = computed(() => !runningDiffers.value && !missingMonitor.value && validation.value.length === 0)
const receiveStatus = body => {
  rememberLocalMonitorDevices(body.devices || [])
  rememberLocalMonitorTimingLimits(body.timing_limits || [])
  status.value = body
}
</script>

<template>
  <section class="config-page local-display" :aria-label="$t('config.local_display_surface')">
    <fieldset class="local-display-surfaces">
      <legend class="visually-hidden">{{ $t('config.local_display_surface') }}</legend>
      <label
        v-for="surface in surfaces"
        :key="surface.value"
        class="local-display-surface"
        :class="{
          selected: props.config.local_display_surface === surface.value,
        }"
      >
        <input
          v-model="props.config.local_display_surface"
          type="radio"
          name="local_display_surface"
          :value="surface.value"
        />
        <i :class="surface.icon" aria-hidden="true"></i>
        <span>{{ $t(surface.nameKey) }}</span>
      </label>
    </fieldset>

    <LocalMonitorSession
      ref="session"
      :draft-surface="props.config.local_display_surface"
      :pending-restart="runningDiffers"
      :inventory="true"
      :can-start="canStart"
      @status="receiveStatus"
    />

    <p
      v-if="runningDiffers && status && props.config.local_display_surface !== status.surface"
      class="surface-changed"
      role="status"
    >
      <i class="fa-solid fa-circle-info"></i> {{ $t('config.local_display_surface_desc') }}
    </p>
    <p v-if="missingMonitor" class="alert alert-warning mt-3" role="status">
      {{ $t('config.local_monitor_saved_missing') }}
    </p>
    <p v-if="props.config.local_display_surface === 'off'">{{ $t('config.local_display_off_desc') }}</p>
    <ArGlasses
      @updated="session?.refresh()"
      :showing-session-hint="status?.surface === 'ar_glasses' && status.available === false"
      v-if="props.config.local_display_surface === 'ar_glasses'"
      :config="props.config"
    />
    <LocalMonitor
      v-else-if="props.config.local_display_surface === 'shutter_monitor'"
      :config="props.config"
      :status="status"
      @refresh="session?.refresh(true)"
    />
  </section>
</template>

<style scoped>
.local-display-surfaces {
  display: flex;
  flex-wrap: wrap;
  align-items: stretch;
  gap: 9px;
  margin-bottom: 22px;
}
.local-display-surface {
  display: flex;
  align-items: center;
  justify-content: center;
  gap: 10px;
  cursor: pointer;
  background: var(--apollo-surface);
  border: 1px solid var(--apollo-border);
  padding: 11px 17px;
  border-radius: var(--apollo-radius-control);
  font-size: var(--apollo-text-caption);
  font-weight: 600;
}
.local-display-surface input {
  position: absolute;
  opacity: 0;
  width: 1px;
  height: 1px;
}
.local-display-surface:focus-within {
  outline: 2px solid var(--apollo-focus);
  outline-offset: 3px;
}
.local-display-surface.selected,
.local-display-surface:hover {
  color: var(--apollo-accent);
  background: var(--apollo-accent-deep);
  border-color: currentColor;
}
.surface-changed {
  margin: 14px 0;
  color: var(--apollo-text-secondary);
  font-size: var(--apollo-text-caption);
}
.surface-changed i {
  color: var(--apollo-accent);
}
@media (max-width: 650px) {
  .local-display-surface {
    flex: 1;
    flex-direction: column;
    gap: 6px;
    text-align: center;
    font-size: var(--apollo-text-small);
    padding: 10px 5px;
    line-height: 1.25;
  }
}
</style>
