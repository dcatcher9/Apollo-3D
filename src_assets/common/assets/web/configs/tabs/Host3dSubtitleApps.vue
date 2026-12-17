<script setup>
import { inject, onMounted, onUnmounted, ref } from 'vue'
import { getJson, postJson } from '../../api'

const $t = inject('i18n').t

// Per-application Host 3D subtitle protection. The host applies a change to a running stream at
// once and saves it itself, so this list is independent of the page's Save button.
const apps = ref([])
const readError = ref('')
const saveErrors = ref(new Map())
const savingExecutable = ref('')
let refreshTimer = null
let refreshGeneration = 0

const refresh = async () => {
  const generation = ++refreshGeneration
  try {
    const body = await getJson('./api/host3d/subtitle-apps')
    if (generation !== refreshGeneration) return
    apps.value = body.apps || []
    readError.value = ''
  } catch (reason) {
    if (generation === refreshGeneration)
      readError.value = $t('config.subtitle_apps_read_failed', {
        reason: String(reason),
      })
  }
}

const setEnabled = async (app, event) => {
  const enabled = event.target.checked
  ++refreshGeneration
  savingExecutable.value = app.executable
  try {
    const body = await postJson('./api/host3d/subtitle-apps', {
      executable: app.executable,
      enabled,
    })
    if (body.saved === false)
      saveErrors.value.set(app.executable, $t('config.subtitle_apps_not_saved'))
    else saveErrors.value.delete(app.executable)
  } catch (reason) {
    saveErrors.value.set(
      app.executable,
      $t('config.subtitle_apps_change_failed', { reason: String(reason) }),
    )
  } finally {
    savingExecutable.value = ''
    await refresh()
  }
}

onMounted(() => {
  refresh()
  refreshTimer = setInterval(() => {
    if (!savingExecutable.value) refresh()
  }, 3000)
})

onUnmounted(() => {
  if (refreshTimer !== null) clearInterval(refreshTimer)
})
</script>

<template>
  <div class="subtitle-apps">
    <div class="subtitle-apps-heading">
      <strong>{{ $t('config.subtitle_apps_title') }}</strong>
      <span>{{ $t('config.subtitle_apps_desc') }}</span>
    </div>
    <div v-if="readError" class="alert alert-danger">{{ readError }}</div>
    <div
      v-for="[executable, message] in saveErrors"
      :key="executable"
      class="alert alert-danger"
      role="alert"
    >
      {{ executable }} — {{ message }}
    </div>
    <p v-if="apps.length === 0" class="card-note">
      {{ $t('config.subtitle_apps_empty') }}
    </p>
    <div v-for="app in apps" :key="app.executable" class="simple-toggle-row">
      <div>
        <strong>{{ app.name }}</strong>
        <span class="subtitle-app-path">{{ app.executable }}</span>
      </div>
      <label
        class="form-switch"
        :aria-label="$t('config.subtitle_apps_protect', { app: app.name })"
      >
        <input
          class="form-check-input"
          type="checkbox"
          :checked="app.enabled"
          :disabled="!!savingExecutable"
          @change="setEnabled(app, $event)"
        />
      </label>
    </div>
  </div>
</template>

<style scoped>
.subtitle-apps-heading {
  display: flex;
  flex-direction: column;
  gap: 0.25rem;
  margin-top: 1rem;
}

.subtitle-app-path {
  overflow-wrap: anywhere;
}
</style>
