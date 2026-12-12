<template>
  <div class="apollo-notice">
    <span class="apollo-notice-icon" aria-hidden="true">
      <i class="fa-solid" :class="icon"></i>
    </span>
    <div>
      <strong>{{ heading }}</strong>
      <p>{{ message }}</p>
    </div>
    <slot></slot>
  </div>
</template>

<script setup>
defineProps({
  icon: { type: String, required: true },
  heading: { type: String, required: true },
  message: { type: String, required: true },
})
</script>
