<script setup>
import { computed } from 'vue'
import { settingFlag } from './configs/settingEnabled'

const model = defineModel({ required: true })
const slots = defineSlots()
const props = defineProps({
  class: {
    type: String,
    default: '',
  },
  desc: {
    type: String,
    default: null,
  },
  id: {
    type: String,
    required: true,
  },
  label: {
    type: String,
    default: null,
  },
  localePrefix: {
    type: String,
    default: 'missing-prefix',
  },
  inverseValues: {
    type: Boolean,
    default: false,
  },
  default: {
    type: undefined,
    default: null,
  },
})

// Add the mandatory class values
const extendedClassStr = (() => {
  let values = props.class.split(' ')
  if (!values.includes('form-check')) {
    values.push('form-check')
  }
  return values.join(' ')
})()

// Re-read the representation after a config reload or a change of application.
const checked = computed({
  get() {
    const flag = settingFlag(model.value)
    return flag ? flag.enabled !== props.inverseValues : false
  },
  set(value) {
    const flag = settingFlag(model.value) ?? settingFlag('false')
    model.value = value !== props.inverseValues ? flag.on : flag.off
  },
})
const parsedDefaultPropValue = computed(
  () => settingFlag(props.default)?.enabled,
)

const labelField = props.label ?? `${props.localePrefix}.${props.id}`
const descField = props.desc ?? `${props.localePrefix}.${props.id}_desc`
const showDesc = props.desc !== '' || Object.entries(slots).length > 0
</script>

<template>
  <div :class="extendedClassStr">
    <label
      :for="props.id"
      :class="`form-check-label${showDesc ? ' mb-2' : ''}`"
    >
      {{ $t(labelField) }}
      <div class="mt-0 form-text" v-if="parsedDefaultPropValue !== undefined">
        {{
          $t(
            parsedDefaultPropValue
              ? '_common.enabled_def_cbox'
              : '_common.disabled_def_cbox',
          )
        }}
      </div>
    </label>
    <input
      type="checkbox"
      class="form-check-input"
      :id="props.id"
      v-model="checked"
    />
    <div class="form-text" v-if="showDesc">
      {{ $t(descField) }}
      <slot></slot>
    </div>
  </div>
</template>
