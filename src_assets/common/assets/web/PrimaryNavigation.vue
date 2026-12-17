<script setup>
defineProps({
  items: { type: Array, required: true },
  current: { type: String, required: true },
  bottom: Boolean,
})
</script>

<template>
  <nav
    :class="bottom ? 'apollo-bottom-nav' : 'apollo-primary-nav'"
    :aria-label="$t('navbar.main_navigation')"
  >
    <a
      v-for="item in items"
      :key="item.id"
      :class="[
        bottom ? 'apollo-bottom-link' : 'apollo-nav-link',
        { active: current === item.id },
      ]"
      :href="item.href"
      :aria-current="current === item.id ? 'page' : undefined"
    >
      <i
        class="fa-solid"
        :class="[item.icon, { 'fa-fw': !bottom }]"
        aria-hidden="true"
      ></i>
      <span>{{ $t(item.labelKey) }}</span>
    </a>
  </nav>
</template>
