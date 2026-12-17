<script setup>
defineProps({
  loading: Boolean,
  success: Boolean,
  error: String,
  successMessage: { type: String, required: true },
})
</script>

<template>
  <button
    type="submit"
    class="btn btn-apollo-primary w-100"
    :disabled="loading || success"
  >
    {{ $t('welcome.login') }}
  </button>
  <div v-if="error" class="alert alert-danger" role="alert">
    <b>{{ $t('_common.error') }}</b> {{ error }}
  </div>
  <div v-if="success" class="alert alert-success" role="status">
    <b>{{ $t('_common.success') }}</b> {{ successMessage }}
  </div>
</template>
