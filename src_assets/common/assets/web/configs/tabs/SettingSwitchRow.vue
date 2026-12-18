<script setup>
import { settingFlag } from '../setting-enabled'

const props = defineProps({
  modelValue: [String, Number, Boolean],
  offValue: { type: String, default: 'disabled' },
  label: { type: String, required: true },
  description: { type: String, required: true },
})
const emit = defineEmits(['update:modelValue'])

function update(event) {
  const flag = settingFlag(props.modelValue) ?? settingFlag(props.offValue)
  emit('update:modelValue', event.target.checked ? flag.on : flag.off)
}
</script>

<template>
  <div class="simple-toggle-row">
    <div>
      <strong>{{ label }}</strong>
      <span>{{ description }}</span>
    </div>
    <label class="form-switch">
      <input
        class="form-check-input"
        type="checkbox"
        :aria-label="label"
        :checked="settingFlag(modelValue)?.enabled ?? false"
        @change="update"
      />
    </label>
  </div>
</template>

<style scoped>
.simple-toggle-row span {
  color: var(--apollo-text-secondary);
  font-size: var(--apollo-text-caption);
  font-weight: 400;
}

.simple-toggle-row {
  display: flex;
  align-items: center;
  justify-content: space-between;
  gap: var(--apollo-space-lg);
  padding-top: var(--apollo-space-lg);
  margin-top: var(--apollo-space-lg);
  border-top: 1px solid var(--apollo-border);
}

.simple-toggle-row.flush {
  padding-top: 0;
  margin-top: 0;
  border-top: 0;
}

.simple-toggle-row > div {
  display: grid;
  gap: var(--apollo-space-xs);
}

.form-switch {
  flex: 0 0 auto;
  padding-left: 0;
}

.form-switch .form-check-input {
  width: 2.6rem;
  height: 1.4rem;
  margin: 0;
  cursor: pointer;
}

.tray-taskbar-repair {
  border-top: 1px solid var(--apollo-border);
  margin-top: var(--apollo-space-md);
  padding-top: var(--apollo-space-md);
}
</style>
