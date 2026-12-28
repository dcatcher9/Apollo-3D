<script setup>
import { computed, inject, onBeforeUnmount, ref, useId, watch } from 'vue'
import { ENDS, STEP, fit, keyedValue, limitsOf, mostOf, noteOf, parseWidth, sameDepth, sideView } from './stereo-depth'

// Sets the depth of the 3D source in use: a side view of the scene whose two ends can be pulled, the
// two numbers with minus and plus, and the width of the screen, which limits the far end.
const props = defineProps({
  // The depth from the host's reply: both ends, their defaults and what limits them.
  depth: { type: Object, required: true },
  // ar_glasses or shutter_monitor
  surface: { type: String, required: true },
  disabled: Boolean,
})
const emit = defineEmits(['move', 'width'])
const $t = inject('i18n').t
const id = useId()
const limits = computed(() => limitsOf(props.depth))
const view = computed(() => fit(props.depth, 'front', limits.value))
const initial = computed(() => ({ front: props.depth.front_default, behind: props.depth.behind_default }))

// Every change goes to the owner of the depth at once. The last wish stays here for the sentence that
// says why a rail ends.
const asked = ref(null)
const select = (wish, moved) => {
  const next = fit(wish, moved, limits.value)
  asked.value = next
  if (!sameDepth(next, view.value)) emit('move', { front: next.front, behind: next.behind })
}
const note = computed(() => {
  const reached = asked.value && sameDepth(asked.value, view.value) ? asked.value : view.value
  return $t(`stereo_depth.${noteOf(reached, limits.value)}`, {
    total: limits.value.total,
    behind: limits.value.behind,
  })
})

const drawing = ref(null)
const pixels = ref(0)
const side = computed(() => sideView(view.value, limits.value, pixels.value))
const resized = new ResizeObserver(([entry]) => {
  pixels.value = entry.contentRect.width
})
watch(drawing, element => {
  resized.disconnect()
  if (element) resized.observe(element)
})
onBeforeUnmount(() => resized.disconnect())

// Pulling. The grips, the person and the mountains speak for themselves; on the empty floor the
// nearer end is taken. Only the way of the hand counts, so nothing jumps when it takes hold.
const TREMBLE = 6 // pixels
const grips = {}
const hot = ref('') // the end under the pointer or in the hand
let pull = null
const endUnder = event => {
  const end = event.target.closest('[data-end]')?.dataset.end
  if (end) return end
  const box = drawing.value.getBoundingClientRect()
  return ((event.clientX - box.left) / box.width) * side.value.width > side.value.middle ? 'front' : 'behind'
}
const takeHold = event => {
  // A second finger does not take over. A primary pointer does: the hand before it is gone.
  if (event.button || props.disabled || (pull && !event.isPrimary)) return
  const end = endUnder(event)
  drawing.value.setPointerCapture(event.pointerId)
  pull = { id: event.pointerId, x: event.clientX, end, from: view.value, moving: false }
  hot.value = end
  grips[end].focus({ preventScroll: true, focusVisible: false })
  if (event.pointerType === 'mouse') event.preventDefault()
}
const pullOn = event => {
  if (!pull && !props.disabled) hot.value = endUnder(event)
  if (pull?.id !== event.pointerId) return
  // The button may have come up where this page did not hear of it.
  if (!event.buttons || props.disabled) return endPull(event)
  if (!pull.moving) {
    const way = event.clientX - pull.x
    if (Math.abs(way) < TREMBLE) return
    pull.moving = true
    pull.x += Math.sign(way) * TREMBLE
  }
  const { end, from } = pull
  const unitsPerPixel = side.value.width / drawing.value.getBoundingClientRect().width
  const percent = ((event.clientX - pull.x) * unitsPerPixel) / side.value.scale
  select({ ...from, [end]: from[end] + (end === 'front' ? percent : -percent) }, end)
}
const endPull = event => {
  // Another finger may come and go while this one holds.
  if (event.pointerId === pull?.id) pull = null
}

const canStep = (end, sign) =>
  !props.disabled && (sign > 0 ? view.value[end] < mostOf(end, limits.value) - 1e-6 : view.value[end] > 0)
const stepButton = (end, sign) => ({
  type: 'button',
  disabled: props.disabled,
  // At the end of its rail a button does nothing and says so. A disabled one would drop the focus.
  'aria-disabled': !canStep(end, sign),
  'aria-label': $t(sign > 0 ? 'stereo_depth.more' : 'stereo_depth.less', { end: $t(`stereo_depth.${end}`) }),
  onClick: () => canStep(end, sign) && select({ ...view.value, [end]: view.value[end] + sign * STEP }, end),
})

const pressKey = (event, end) => {
  if (props.disabled || pull || event.ctrlKey || event.altKey || event.metaKey) return
  const value = keyedValue(event.key, event.shiftKey, end, view.value[end], limits.value)
  if (value === null) return
  event.preventDefault()
  select({ ...view.value, [end]: value }, end)
}
// A focused grip speaks its own value; the numbers speak when a button changed them. The drawing's
// frame listens for it: an <svg> with a focus listener would itself be a stop of the Tab key.
const gripFocused = ref(false)

const typedWidth = ref(null) // what stands in the field until the host has a new width
const widthWrong = ref(false)
const typeWidth = event => {
  typedWidth.value = event.target.value
  widthWrong.value = false
}
const saveWidth = event => {
  const metres = parseWidth(event.target.value)
  widthWrong.value = metres === null
  if (!widthWrong.value && metres !== props.depth.screen_width) emit('width', metres)
}
watch(
  () => props.depth.screen_width,
  () => {
    typedWidth.value = null
    widthWrong.value = false
  },
)
</script>

<template>
  <div class="stereo-depth" :class="{ 'is-off': disabled }">
    <div class="head">
      <h3>{{ $t('stereo_depth.title') }}</h3>
      <button
        type="button"
        class="btn btn-apollo-quiet"
        :disabled="disabled || sameDepth(view, initial)"
        @click="select(initial, 'front')"
      >
        {{ $t('stereo_depth.default') }}
      </button>
    </div>
    <div class="parts">
      <div
        ref="drawing"
        class="drawing"
        @pointerdown="takeHold"
        @pointermove="pullOn"
        @pointerup="endPull"
        @pointercancel="endPull"
        @pointerleave="pull || (hot = '')"
        @focusin="gripFocused = true"
        @focusout="gripFocused = false"
      >
        <svg
          :viewBox="side.viewBox"
          :class="hot && `is-${hot}-hot`"
          role="group"
          :aria-label="$t('stereo_depth.title')"
        >
          <defs>
            <linearGradient :id="`${id}-sky`" x2="0" y2="1">
              <stop class="sky" />
              <stop class="sky-low" offset="1" />
            </linearGradient>
          </defs>
          <g aria-hidden="true">
            <polygon class="floor-behind" :points="side.floorBehind" />
            <polygon class="floor-front" :points="side.floorFront" />
            <template v-for="layer in side.layers" :key="layer.kind">
              <polygon v-if="layer.kind === 'screen'" class="screen" :points="side.screen" />
              <g v-else-if="layer.kind === 'mountains'" data-end="behind" :transform="layer.transform">
                <rect class="paper" width="100" height="100" rx="2" :fill="`url(#${id}-sky)`" />
                <circle class="sun" cx="76" cy="22" r="8" />
                <path class="hill-far" d="M0 72L18 44L33 62L55 26L78 58L90 46L100 56V100H0Z" />
                <path class="hill" d="M0 84L26 64L50 80L72 66L100 82V100H0Z" />
                <rect class="board" x="1" y="1" width="98" height="98" />
              </g>
              <g v-else-if="layer.kind === 'trees'" class="trees" :transform="layer.transform">
                <rect class="trunk" x="17" y="66" width="6" height="34" />
                <ellipse class="tree paper" cx="20" cy="50" rx="17" ry="24" />
                <rect class="trunk" x="80" y="72" width="5" height="28" />
                <ellipse class="tree paper" cx="82.5" cy="60" rx="13" ry="18" />
              </g>
              <path
                v-else
                class="person"
                data-end="front"
                :transform="layer.transform"
                d="M50 20a9 10 0 0 1 0 20a9 10 0 0 1 0-20ZM41 43H59Q66 43 67 51L70 73H63L61 60V100H52V80H48V100H39V60L37 73H30L33 51Q34 43 41 43Z"
              />
            </template>
            <line class="rail" v-bind="side.rail" />
            <line v-if="side.strongRail" class="rail is-strong" v-bind="side.strongRail" />
            <g v-for="tick in side.ticks" :key="tick.percent" class="tick" :transform="`translate(${tick.at})`">
              <line y1="10" y2="18" />
              <text y="37" :font-size="side.tick">{{ tick.percent }}</text>
            </g>
            <line class="reach" v-bind="side.reach" />
            <line v-if="side.strongReach" class="reach is-strong" v-bind="side.strongReach" />
            <line class="foot" v-bind="side.foot" />
            <g :transform="`translate(${side.width - 58} 150)`">
              <path class="viewer" d="M-3 -24a21 21 0 1 1 -.1 0ZM-28 66Q-28 26 2 26Q32 26 32 66Z" />
              <rect class="visor" x="-32" y="-13" width="27" height="17" rx="6" />
            </g>
            <text :x="side.screenLabel[0]" :y="side.screenLabel[1]" :font-size="side.label">
              {{ $t('stereo_depth.screen') }}
            </text>
            <text :x="side.width - 56" y="103" :font-size="side.label">{{ $t('stereo_depth.viewer') }}</text>
          </g>
          <g
            v-for="end in ENDS"
            :key="end"
            :ref="element => (grips[end] = element)"
            class="grip"
            :class="{ 'is-hot': hot === end }"
            :data-end="end"
            :transform="`translate(${side.grips[end]})`"
            role="slider"
            :tabindex="disabled ? -1 : 0"
            :aria-label="$t(`stereo_depth.${end}`)"
            aria-valuemin="0"
            :aria-valuemax="mostOf(end, limits)"
            :aria-valuenow="view[end]"
            :aria-valuetext="$t('stereo_depth.percent', { value: view[end].toFixed(1) })"
            :aria-disabled="disabled"
            @keydown="pressKey($event, end)"
          >
            <circle r="19" />
            <path d="M-4 -5L-9 0L-4 5M4 -5L9 0L4 5" />
          </g>
        </svg>
      </div>

      <div class="numbers">
        <div v-for="end in ['front', 'behind']" :key="end" class="number" :class="`is-${end}`">
          <button v-bind="stepButton(end, -1)"><i class="fa-solid fa-minus"></i></button>
          <div>
            <output :aria-live="gripFocused ? 'off' : 'polite'">{{ view[end].toFixed(1) }}<small>%</small></output>
            <span>
              <i class="fa-solid" :class="end === 'front' ? 'fa-user' : 'fa-mountain'"></i>
              {{ $t(`stereo_depth.${end}`) }}
            </span>
          </div>
          <button v-bind="stepButton(end, 1)"><i class="fa-solid fa-plus"></i></button>
        </div>
      </div>

      <div class="words">
        <p class="note" role="status">{{ note }}</p>
        <p>{{ $t('stereo_depth.applies') }}</p>
      </div>

      <div class="width">
        <label :for="`${id}-width`">{{ $t('stereo_depth.width') }}</label>
        <input
          :id="`${id}-width`"
          class="form-control"
          type="text"
          inputmode="decimal"
          autocomplete="off"
          :value="typedWidth ?? (depth.screen_width || '')"
          :disabled="disabled"
          :aria-invalid="widthWrong"
          :aria-describedby="`${id}-width-note`"
          @input="typeWidth"
          @change="saveWidth"
        />
        <span>{{ $t('stereo_depth.width_unit') }}</span>
        <p :id="`${id}-width-note`" :class="{ wrong: widthWrong }">
          {{ widthWrong ? $t('stereo_depth.width_wrong') : $t(`stereo_depth.width_${surface}`) }}
        </p>
      </div>
    </div>
  </div>
</template>

<style scoped>
.stereo-depth {
  container-type: inline-size;
}
.head {
  display: flex;
  align-items: center;
  flex-wrap: wrap;
  gap: 10px 24px;
}
.head h3 {
  margin: 0;
  font-size: var(--apollo-text-caption);
  font-weight: 600;
}
.head .btn {
  margin-left: auto;
}
.wrong {
  color: var(--apollo-danger);
}
.parts {
  display: grid;
  gap: 14px 32px;
  margin-top: 6px;
}

.drawing {
  cursor: ew-resize;
  touch-action: pan-y;
  user-select: none;
  -webkit-user-select: none;
}
.drawing svg {
  display: block;
  width: 100%;
  height: auto;
}
.drawing text {
  fill: var(--apollo-text-secondary);
  font-weight: 600;
  text-anchor: middle;
}
.drawing line {
  stroke-linecap: round;
}
.floor-behind {
  fill: var(--apollo-border);
}
.floor-front {
  fill: var(--apollo-accent-deep);
}
.screen,
.trees {
  pointer-events: none;
}
.screen {
  fill: color-mix(in srgb, var(--apollo-surface-raised) 25%, transparent);
  stroke-linejoin: round;
}
.screen,
.foot {
  stroke: var(--apollo-text-primary);
  stroke-width: 4;
}
.sky {
  stop-color: var(--apollo-depth-sky);
}
.sky-low {
  stop-color: var(--apollo-depth-sky-low);
}
.sun {
  fill: var(--apollo-depth-sun);
}
.hill {
  fill: var(--apollo-depth-hill);
}
.hill-far {
  fill: var(--apollo-depth-hill-far);
}
.tree {
  fill: var(--apollo-depth-tree);
}
.trunk {
  fill: var(--apollo-depth-trunk);
}
.paper,
.person,
.board {
  vector-effect: non-scaling-stroke;
}
.paper {
  stroke: var(--apollo-depth-edge);
  stroke-width: 1.2;
}
.person {
  fill: var(--apollo-depth-person);
  stroke: var(--apollo-depth-person-edge);
  stroke-width: 1.6;
  stroke-linejoin: round;
}
.is-front-hot .person {
  fill: var(--apollo-depth-person-held);
}
.board {
  fill: none;
  stroke: transparent;
  stroke-width: 4;
}
.is-behind-hot .board {
  stroke: var(--apollo-accent-bright);
}
.viewer {
  fill: var(--apollo-text-secondary);
}
.visor {
  fill: var(--apollo-accent);
}
.rail {
  stroke: var(--apollo-border-strong);
  stroke-width: 7;
}
.reach {
  stroke: var(--apollo-accent);
  stroke-width: 9;
}
.rail.is-strong,
.reach.is-strong {
  stroke: var(--apollo-depth-strong);
}
.tick line {
  stroke: var(--apollo-text-secondary);
  stroke-width: 2;
  opacity: 0.6;
}
/* A ring in the colour of the text shows the focus. The shared outline has the colour of the grip and
   would be a square around it. */
.grip {
  outline: none;
}
.grip circle {
  fill: var(--apollo-accent);
  stroke: var(--apollo-surface);
  stroke-width: 4;
}
.grip path {
  fill: none;
  stroke: var(--apollo-on-accent);
  stroke-width: 3.4;
  stroke-linecap: round;
  stroke-linejoin: round;
}
.grip.is-hot circle,
.grip:focus-visible circle {
  fill: var(--apollo-accent-bright);
}
.grip:focus-visible circle {
  stroke: var(--apollo-text-primary);
}

.numbers {
  display: grid;
  gap: 8px;
}
.number {
  display: grid;
  grid-template-columns: 44px minmax(0, 1fr) 44px;
  align-items: center;
  padding: 5px;
  border: 1px solid var(--apollo-border);
  border-radius: var(--apollo-radius-card);
  text-align: center;
}
.number button {
  height: 44px;
  border: 0;
  border-radius: var(--apollo-radius-control);
  color: var(--apollo-text-primary);
  background: var(--apollo-surface-sunken);
  touch-action: manipulation;
  user-select: none;
  -webkit-user-select: none;
}
.number button:hover {
  color: var(--apollo-accent);
}
.number button[aria-disabled='true'] {
  color: var(--apollo-text-disabled);
}
.number output {
  display: block;
  color: var(--apollo-accent);
  font-size: var(--apollo-text-title);
  font-weight: 650;
  font-variant-numeric: tabular-nums;
  letter-spacing: -0.02em;
  line-height: 1.2;
}
.number small {
  margin-left: 0.2em;
  font-size: var(--apollo-text-small);
  letter-spacing: 0;
}
.number span {
  display: block;
  color: var(--apollo-text-secondary);
  font-size: var(--apollo-text-small);
  font-weight: 600;
  line-height: 1.25;
}

.words,
.width {
  color: var(--apollo-text-secondary);
  font-size: var(--apollo-text-caption);
}
.words p {
  margin: 0 0 6px;
}
/* Room for two lines, so that nothing below moves when the sentence changes under a moving hand. */
.words .note {
  min-height: 3em;
  color: var(--apollo-text-primary);
}
.width {
  display: grid;
  grid-template-columns: auto 5.5rem 1fr;
  align-items: center;
  gap: 6px 10px;
}
.width label {
  color: var(--apollo-text-primary);
  font-weight: 600;
}
.width p {
  grid-column: 1 / -1;
  margin: 0;
  font-size: var(--apollo-text-small);
}

.is-off .drawing,
.is-off .numbers {
  opacity: 0.4;
  pointer-events: none;
}

/* Side by side they stand as in the drawing. */
@container (min-width: 471px) and (max-width: 759px) {
  .numbers {
    grid-template-columns: repeat(2, minmax(0, 1fr));
    gap: 12px;
  }
  .number.is-behind {
    order: -1;
  }
  /* Every sentence fits one line here. */
  .words .note {
    min-height: 0;
  }
}
@container (min-width: 760px) {
  .parts {
    grid-template-columns: minmax(0, 1.5fr) minmax(290px, 1fr);
    grid-template-rows: auto auto 1fr;
    margin-top: 16px;
  }
  .drawing {
    grid-row: 1 / -1;
    align-self: center;
  }
}
</style>
