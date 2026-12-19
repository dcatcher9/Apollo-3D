<script setup>
import { computed, ref, watch } from 'vue'
import { depthPadPosition, depthPadPoint } from './depth-pad'

const props = defineProps({
  position: { type: Object, required: true },
  home: { type: Object, required: true },
  limits: { type: Object, required: true },
  disabled: Boolean,
})
const emit = defineEmits(['move'])
const plot = ref(null)
const drag = ref(null)
const current = computed(() => depthPadPoint(props.position, props.limits))
const origin = computed(() => depthPadPoint(props.home, props.limits))
const cursor = computed(() => drag.value ?? current.value)
const pct = value => value * 100 + '%'
const move = event => {
  const grip = drag.value
  if (!grip || grip.id !== event.pointerId || props.disabled) return
  const box = plot.value.getBoundingClientRect()
  grip.x = Math.max(0, Math.min(1, (event.clientX - box.left - grip.dx) / box.width))
  grip.y = Math.max(0, Math.min(1, (event.clientY - box.top - grip.dy) / box.height))
  const next = depthPadPosition(grip.x, grip.y, props.limits)
  if (next.strength !== props.position.strength || next.zero_adjustment !== props.position.zero_adjustment)
    emit('move', next)
}
const start = event => {
  if (drag.value || props.disabled || event.button !== 0) return
  const box = plot.value.getBoundingClientRect()
  const dx = event.clientX - box.left - current.value.x * box.width
  const dy = event.clientY - box.top - current.value.y * box.height
  const hit = Math.hypot(dx, dy) < 17
  plot.value.focus({ preventScroll: true })
  plot.value.setPointerCapture(event.pointerId)
  drag.value = { id: event.pointerId, dx: hit ? dx : 0, dy: hit ? dy : 0, ...current.value }
  move(event)
}
const end = event => {
  if (drag.value?.id === event.pointerId) drag.value = null
}
watch(
  () => props.disabled,
  () => {
    drag.value = null
  },
)
const keydown = event => {
  if (props.disabled || drag.value) return
  const { x, y } = current.value
  const sx = 0.05 / (props.limits.strength_max - props.limits.strength_min)
  const sy = 0.01 / (props.limits.zero_adjustment_max - props.limits.zero_adjustment_min)
  const target = { ArrowLeft: [x - sx, y], ArrowRight: [x + sx, y], ArrowUp: [x, y - sy], ArrowDown: [x, y + sy] }[
    event.key
  ]
  if (!target && event.key !== 'Home') return
  event.preventDefault()
  emit('move', target ? depthPadPosition(...target, props.limits) : props.home)
}
</script>

<template>
  <div class="depth-pad" :class="{ disabled }">
    <span class="closer">{{ $t('local_monitor_session.closer') }} ↑</span>
    <span class="less">{{ $t('local_monitor_session.less_depth') }}</span>
    <div
      ref="plot"
      class="plot"
      role="group"
      :tabindex="disabled ? -1 : 0"
      :aria-disabled="disabled"
      :aria-label="
        $t('local_monitor_session.strength_label') +
        ' ' +
        position.strength.toFixed(2) +
        ' · ' +
        $t('local_monitor_session.placement_label') +
        ' ' +
        position.zero_adjustment.toFixed(2)
      "
      aria-keyshortcuts="ArrowUp ArrowDown ArrowLeft ArrowRight Home"
      @pointerdown.prevent="start"
      @pointermove="move"
      @pointerup="end"
      @lostpointercapture="end"
      @pointercancel="end"
      @keydown="keydown"
    >
      <span class="origin" :style="{ left: pct(origin.x), top: pct(origin.y) }"></span>
      <span class="hair vertical" :style="{ left: pct(cursor.x) }"></span>
      <span class="hair horizontal" :style="{ top: pct(cursor.y) }"></span>
      <span class="grip" :style="{ left: pct(cursor.x), top: pct(cursor.y) }"></span>
    </div>
    <span class="more">{{ $t('local_monitor_session.more_depth') }}</span>
    <span class="farther">{{ $t('local_monitor_session.farther') }} ↓</span>
  </div>
</template>
<style scoped>
.depth-pad {
  display: grid;
  grid-template-columns: 18% 1fr 18%;
  grid-template-rows: 52px minmax(160px, 1fr) 52px;
  align-items: center;
  text-align: center;
  user-select: none;
  background: var(--apollo-surface-sunken);
  border: 1px solid var(--apollo-border);
  border-radius: var(--apollo-radius-card);
  font-size: var(--apollo-text-caption);
  font-weight: 600;
  color: var(--apollo-text-secondary);
}
.closer,
.farther {
  grid-column: 2;
}
.less,
.more {
  grid-row: 2;
  padding: 4px;
  line-height: 1.3;
  text-wrap: balance;
  overflow-wrap: anywhere;
}
.more {
  grid-column: 3;
}
.plot {
  scroll-margin-block: 130px;
  position: relative;
  grid-area: 2/2;
  align-self: stretch;
  cursor: crosshair;
  touch-action: none;
  direction: ltr;
  background:
    radial-gradient(circle, color-mix(in srgb, var(--apollo-text-secondary) 47%, transparent) 1px, transparent 1.2px)
      center/5% 5%,
    linear-gradient(135deg, transparent, color-mix(in srgb, var(--apollo-accent) 8%, transparent));
  box-shadow: 0 0 0 1px var(--apollo-border);
}
.plot:focus-visible {
  outline: 2px solid var(--apollo-focus);
  outline-offset: 6px;
}
.plot span {
  position: absolute;
  pointer-events: none;
}
.hair {
  background: var(--apollo-accent);
  opacity: 0.65;
}
.vertical {
  width: 1px;
  top: 0;
  bottom: 0;
}
.horizontal {
  height: 1px;
  left: 0;
  right: 0;
}
.origin,
.grip {
  transform: translate(-50%, -50%);
  background: var(--apollo-accent);
}
.origin {
  width: 9px;
  height: 9px;
  transform: translate(-50%, -50%) rotate(45deg);
  opacity: 0.7;
}
.grip {
  pointer-events: auto;
  cursor: grab;
  width: 24px;
  height: 24px;
  border: 2px solid var(--apollo-surface);
  border-radius: 50%;
  box-shadow: 0 0 0 6px color-mix(in srgb, var(--apollo-accent) 23%, transparent);
  display: grid;
  place-items: center;
}
.grip:after {
  content: '';
  width: 6px;
  height: 6px;
  background: var(--apollo-on-accent);
  border-radius: 50%;
}
.plot:active .grip {
  background: var(--apollo-accent-bright);
}
.disabled {
  opacity: 0.5;
}
.disabled .plot {
  cursor: default;
  touch-action: auto;
}
@container (max-width:860px) {
  .depth-pad {
    font-size: var(--apollo-text-small);
    grid-template-columns: 19% 1fr 19%;
  }
}
</style>
