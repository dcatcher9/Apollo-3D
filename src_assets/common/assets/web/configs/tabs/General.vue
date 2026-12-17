<script setup>
import Checkbox from '../../Checkbox.vue'
import PrepCommands from '../../PrepCommands.vue'

defineProps({ config: Object })
defineEmits(['dirty'])
</script>

<template>
  <div id="general" class="config-page">
    <!-- Locale -->
    <div class="mb-3">
      <label for="locale" class="form-label">{{ $t('config.locale') }}</label>
      <select id="locale" class="form-select" v-model="config.locale">
        <option value="bg">Български (Bulgarian)</option>
        <option value="cs">Čeština (Czech)</option>
        <option value="de">Deutsch (German)</option>
        <option value="en">English</option>
        <option value="en_GB">English, UK</option>
        <option value="en_US">English, US</option>
        <option value="es">Español (Spanish)</option>
        <option value="fr">Français (French)</option>
        <option value="hu">Magyar (Hungarian)</option>
        <option value="it">Italiano (Italian)</option>
        <option value="ja">日本語 (Japanese)</option>
        <option value="ko">한국어 (Korean)</option>
        <option value="pl">Polski (Polish)</option>
        <option value="pt">Português (Portuguese)</option>
        <option value="pt_BR">
          Português, Brasileiro (Portuguese, Brazilian)
        </option>
        <option value="ru">Русский (Russian)</option>
        <option value="sv">svenska (Swedish)</option>
        <option value="tr">Türkçe (Turkish)</option>
        <option value="uk">Українська (Ukrainian)</option>
        <option value="vi">Tiếng Việt (Vietnamese)</option>
        <option value="zh">简体中文 (Chinese Simplified)</option>
        <option value="zh_TW">繁體中文 (Chinese Traditional)</option>
      </select>
      <div class="form-text">{{ $t('config.locale_desc') }}</div>
    </div>

    <!-- Sunshine 3D Name -->
    <div class="mb-3">
      <label for="sunshine_name" class="form-label">{{
        $t('config.sunshine_name')
      }}</label>
      <input
        type="text"
        class="form-control"
        id="sunshine_name"
        placeholder="Sunshine 3D"
        v-model="config.sunshine_name"
      />
      <div class="form-text">{{ $t('config.sunshine_name_desc') }}</div>
    </div>

    <!-- Log Level -->
    <div class="mb-3">
      <label for="min_log_level" class="form-label">{{
        $t('config.min_log_level')
      }}</label>
      <select
        id="min_log_level"
        class="form-select"
        v-model="config.min_log_level"
      >
        <option value="0">{{ $t('config.min_log_level_0') }}</option>
        <option value="1">{{ $t('config.min_log_level_1') }}</option>
        <option value="2">{{ $t('config.min_log_level_2') }}</option>
        <option value="3">{{ $t('config.min_log_level_3') }}</option>
        <option value="4">{{ $t('config.min_log_level_4') }}</option>
        <option value="5">{{ $t('config.min_log_level_5') }}</option>
        <option value="6">{{ $t('config.min_log_level_6') }}</option>
      </select>
      <div class="form-text">{{ $t('config.min_log_level_desc') }}</div>
    </div>

    <!-- Runtime diagnostics -->
    <Checkbox
      class="mb-3"
      id="diagnostics"
      locale-prefix="config"
      v-model="config.diagnostics"
      default="false"
    ></Checkbox>

    <!-- Global Preparation Commands -->
    <div id="global_prep_cmd" class="mb-3 d-flex flex-column">
      <label class="form-label">{{ $t('config.global_prep_cmd') }}</label>
      <div class="form-text pre-wrap">
        {{ $t('config.global_prep_cmd_desc') }}
      </div>
      <PrepCommands
        v-if="Array.isArray(config.global_prep_cmd)"
        v-model="config.global_prep_cmd"
        @update:model-value="$emit('dirty')"
      />
      <div v-else class="alert alert-warning" role="alert">
        <p>{{ $t('config.prep_invalid') }}</p>
        <pre>{{ config.global_prep_cmd }}</pre>
        <!-- Two statements: Vue needs the semicolon that Prettier would remove. -->
        <!-- prettier-ignore-attribute @click -->
        <button
          type="button"
          class="btn btn-outline-danger"
          @click="config.global_prep_cmd = []; $emit('dirty')"
        >
          {{ $t('config.prep_clear') }}
        </button>
      </div>
    </div>

    <Checkbox
      v-for="key in ['enable_pairing', 'enable_discovery', 'system_tray']"
      :key="key"
      :id="key"
      v-model="config[key]"
      class="mb-3"
      locale-prefix="config"
      default="true"
    />

    <!-- Hide Tray Controls -->
    <Checkbox
      class="mb-3"
      id="hide_tray_controls"
      locale-prefix="config"
      v-model="config.hide_tray_controls"
      default="false"
    ></Checkbox>
  </div>
</template>

<style scoped></style>
