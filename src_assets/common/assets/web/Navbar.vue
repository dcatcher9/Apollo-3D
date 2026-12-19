<script setup>
import { computed, onMounted, onUnmounted, ref } from 'vue'
import ThemeToggle from './ThemeToggle.vue'
import PrimaryNavigation from './PrimaryNavigation.vue'
import { getJson } from './api'

const version = ref('')

const hash = ref(window.location.hash)
const syncHash = () => {
  hash.value = window.location.hash
}
onMounted(() => window.addEventListener('hashchange', syncHash))
onUnmounted(() => window.removeEventListener('hashchange', syncHash))

const primaryItems = [
  { id: 'overview', labelKey: 'navbar.overview', href: './', icon: 'fa-house' },
  { id: 'local', labelKey: 'config.local_display_surface', href: './config#local-display', icon: 'fa-display' },
  {
    id: 'devices',
    labelKey: 'navbar.devices',
    href: './pin',
    icon: 'fa-vr-cardboard',
  },
  {
    id: 'library',
    labelKey: 'navbar.library',
    href: './apps',
    icon: 'fa-table-cells-large',
  },
  {
    id: 'conversion',
    labelKey: 'navbar.convert',
    href: './offline-conversion',
    icon: 'fa-film',
  },
  {
    id: 'settings',
    labelKey: 'navbar.settings',
    href: './config#essential',
    icon: 'fa-sliders',
  },
]

const mobileItems = primaryItems.filter(item => item.id !== 'local')
const currentPage = computed(() => {
  const path = window.location.pathname.replace(/\/$/, '')
  const page = path.substring(path.lastIndexOf('/') + 1).replace(/\.html$/, '')
  if (!page || page === 'index') return 'overview'
  if (page === 'config') return hash.value === '#local-display' ? 'local' : 'settings'
  if (page === 'troubleshooting') return 'help'
  return primaryItems.find(item => item.href === './' + page)?.id ?? ''
})

onMounted(async () => {
  try {
    const host = await getJson('./api/version')
    version.value = host.version || ''
  } catch (error) {
    console.debug('Sunshine 3D version is unavailable', error)
  }
})
</script>

<template>
  <aside class="apollo-sidebar" :aria-label="$t('navbar.sidebar_label')">
    <a class="apollo-brand" href="./" :aria-label="$t('navbar.brand_label')">
      <span class="apollo-brand-mark">
        <img :src="'./images/logo-sunshine3d-45.png'" alt="" />
      </span>
      <span class="apollo-brand-copy">
        <strong>Sunshine 3D</strong>
      </span>
    </a>

    <PrimaryNavigation :items="primaryItems" :current="currentPage" />

    <div class="apollo-sidebar-footer">
      <a
        class="apollo-nav-link apollo-help-link"
        :class="{ active: currentPage === 'help' }"
        href="./troubleshooting"
        :aria-current="currentPage === 'help' ? 'page' : undefined"
      >
        <i class="fa-solid fa-fw fa-circle-question" aria-hidden="true"></i>
        <span>{{ $t('navbar.help_logs') }}</span>
      </a>
      <ThemeToggle />
      <p v-if="version" class="apollo-version">Sunshine 3D {{ version }}</p>
    </div>
  </aside>

  <header class="apollo-mobile-header">
    <a class="apollo-mobile-brand" href="./" :aria-label="$t('navbar.brand_label')">
      <img :src="'./images/logo-sunshine3d-45.png'" alt="" />
      <strong>Sunshine 3D</strong>
    </a>
    <div class="apollo-mobile-actions">
      <a
        class="apollo-mobile-utility"
        href="./troubleshooting#logs"
        :aria-label="$t('navbar.open_debug_log')"
        :title="$t('navbar.debug_log')"
      >
        <i class="fa-solid fa-file-lines" aria-hidden="true"></i>
      </a>
      <ThemeToggle compact />
    </div>
  </header>

  <PrimaryNavigation bottom :items="mobileItems" :current="currentPage === 'local' ? 'settings' : currentPage" />
</template>
