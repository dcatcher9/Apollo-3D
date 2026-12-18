<template>
  <main class="apollo-auth-page" role="main">
    <section class="apollo-auth-shell is-compact" aria-labelledby="login-title">
      <div class="apollo-auth-card">
        <header class="apollo-auth-brand">
          <span class="apollo-auth-mark">
            <!-- Bound, so the build leaves the address of this served file as written. -->
            <img :src="'./images/logo-sunshine3d-45.png'" alt="" />
          </span>
          <div>
            <p class="apollo-eyebrow">{{ $t('welcome.eyebrow') }}</p>
            <h1 id="login-title">{{ $t('welcome.greeting') }}</h1>
          </div>
        </header>
        <form class="apollo-auth-form" @submit.prevent="login">
          <div>
            <label for="usernameInput" class="form-label">{{ $t('_common.username') }}</label>
            <input
              type="text"
              class="form-control"
              id="usernameInput"
              autocomplete="username"
              v-model="passwordData.username"
              required
              autofocus
            />
          </div>
          <div>
            <label for="passwordInput" class="form-label">{{ $t('_common.password') }}</label>
            <input
              type="password"
              class="form-control"
              id="passwordInput"
              autocomplete="current-password"
              v-model="passwordData.password"
              required
            />
          </div>
          <div class="form-check">
            <label for="rememberUsername" class="form-check-label">{{ $t('login.remember_username') }}</label>
            <input type="checkbox" class="form-check-input" id="rememberUsername" v-model="rememberUsername" />
          </div>
          <auth-submit
            :loading="loading"
            :success="success"
            :error="error"
            :success-message="$t('welcome.login_success')"
          ></auth-submit>
        </form>
      </div>
    </section>
  </main>
</template>

<script>
import { ref } from 'vue'
import AuthSubmit from './AuthSubmit.vue'
import { loadAutoTheme } from './theme'
import { loadLoginUsername, writePreference } from './preferences.js'
import { ApiError, postJson } from './api'

export default {
  components: { AuthSubmit },
  setup() {
    loadAutoTheme()

    const username = loadLoginUsername()
    return {
      error: ref(''),
      success: ref(false),
      loading: ref(false),
      rememberUsername: ref(Boolean(username)),
      passwordData: {
        username: username || '',
        password: '',
      },
    }
  },
  methods: {
    login() {
      if (this.loading || this.success) return
      const username = this.passwordData.username
      this.error = null
      this.loading = true
      if (!this.rememberUsername) {
        writePreference('login_username', null)
      }
      postJson('./api/login', this.passwordData)
        .then(() => {
          this.loading = false
          this.success = true
          if (this.rememberUsername) {
            writePreference('login_username', username)
          }
          const url = new URL(window.location)
          const redirectUrl = url.searchParams.get('redir')
          const hash = url.hash
          if (redirectUrl && redirectUrl.startsWith('.')) {
            location.href = redirectUrl + hash
          } else {
            location.href = './' + hash
          }
        })
        .catch(e => {
          this.loading = false
          let reason = e.message
          if (e instanceof ApiError) {
            reason =
              e.status === 401
                ? this.$t('login.check_credentials')
                : this.$t('login.server_returned', { status: e.status })
          }
          this.error = this.$t('login.failed', { reason })
        })
    },
  },
}
</script>
