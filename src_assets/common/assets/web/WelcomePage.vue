<template>
  <main class="apollo-auth-page" role="main">
    <section class="apollo-auth-shell" aria-labelledby="welcome-title">
      <div class="apollo-auth-card">
        <header class="apollo-auth-brand">
          <span class="apollo-auth-mark">
            <!-- Bound, so the build leaves the address of this served file as written. -->
            <img :src="'./images/logo-sunshine3d-45.png'" alt="" />
          </span>
          <div>
            <p class="apollo-eyebrow">{{ $t('welcome.eyebrow') }}</p>
            <h1 id="welcome-title">{{ $t('welcome.greeting') }}</h1>
          </div>
        </header>
        <p class="apollo-auth-copy">{{ $t('welcome.create_creds') }}</p>
        <div class="alert alert-warning">
          {{ $t('welcome.create_creds_alert') }}
        </div>
        <form class="apollo-auth-form" @submit.prevent="save">
          <div>
            <label for="usernameInput" class="form-label">{{ $t('_common.username') }}</label>
            <input
              type="text"
              class="form-control"
              id="usernameInput"
              autocomplete="username"
              v-model="passwordData.newUsername"
            />
          </div>
          <div>
            <label for="passwordInput" class="form-label">{{ $t('_common.password') }}</label>
            <input
              type="password"
              class="form-control"
              id="passwordInput"
              autocomplete="new-password"
              v-model="passwordData.newPassword"
              required
            />
          </div>
          <div>
            <label for="confirmPasswordInput" class="form-label">{{ $t('welcome.confirm_password') }}</label>
            <input
              type="password"
              class="form-control"
              id="confirmPasswordInput"
              autocomplete="new-password"
              v-model="passwordData.confirmNewPassword"
              required
            />
          </div>
          <auth-submit
            :loading="loading"
            :success="success"
            :error="error"
            :success-message="$t('welcome.welcome_success')"
          ></auth-submit>
        </form>
      </div>
      <aside class="apollo-resource-stack" :aria-label="$t('resource_card.resources')">
        <Resource-Card></Resource-Card>
      </aside>
    </section>
  </main>
</template>

<script>
import ResourceCard from './ResourceCard.vue'
import AuthSubmit from './AuthSubmit.vue'
import { loadAutoTheme } from './theme'
import { ApiError, postJson } from './api'

export default {
  components: {
    AuthSubmit,
    ResourceCard,
  },
  data() {
    loadAutoTheme()
    return {
      error: null,
      success: false,
      loading: false,
      passwordData: {
        newUsername: 'sunshine3d',
        newPassword: '',
        confirmNewPassword: '',
      },
    }
  },
  methods: {
    save() {
      if (this.loading || this.success) return
      if (this.passwordData.newPassword !== this.passwordData.confirmNewPassword) {
        this.error = this.$t('welcome.password_mismatch')
        return
      }
      this.error = null
      this.loading = true
      postJson('./api/password', this.passwordData)
        .then(rj => {
          this.success = rj.status
          if (this.success === true) {
            setTimeout(() => {
              document.location.reload()
            }, 5000)
          } else {
            this.error = rj.error
          }
        })
        .catch(e => {
          // Validation failures arrive as HTTP 400 with the reason in `error`.
          this.error =
            e instanceof ApiError ? e.message : this.$t('welcome.unreachable', { reason: String(e.message || e) })
        })
        .finally(() => {
          this.loading = false
        })
    },
  },
}
</script>
