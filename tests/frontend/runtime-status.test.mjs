import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { test } from 'node:test'
import vm from 'node:vm'
import { ref } from 'vue'

const assets = new URL('../../src_assets/common/assets/web/', import.meta.url)

test('home polls current runtime state without reading the log or retaining a recovered error', async () => {
  const source = readFileSync(new URL('index.html', assets), 'utf8')
  const calls = []
  let runtime = { depth_model: 'unknown', stream_depth: 'inactive' }
  let poll
  const page = vm.runInNewContext(
    source.slice(
      source.indexOf('  const app = createApp('),
      source.indexOf('  initApp(app)'),
    ) + '\napp',
    {
      createApp: (options) => options,
      Navbar: {},
      Game3dSetup: {},
      LocalMonitorSession: {},
      window: { location: { hash: '' } },
      virtualDisplayStatus: () => ({}),
      startVisibilityPolling: (callback) => {
        poll = callback
      },
      getJson: async (path) => {
        calls.push(path)
        return path === './api/runtime-status' ? runtime : {}
      },
    },
  )
  const state = { ...page.data(), ...page.methods, $t: (key) => key }
  for (const [key, get] of Object.entries(page.computed))
    Object.defineProperty(state, key, { get })
  await page.created.call(state)
  assert.equal(state.readiness[1].status, 'index.status_on_demand')
  for (const [model, stream, expected] of [
    ['building', 'loading', 'status_checking'],
    ['failed', 'inactive', 'status_needs_attention'],
    ['ready', 'loading', 'status_checking'],
    ['ready', 'failed', 'status_needs_attention'],
    ['failed', 'ready', 'status_ready'],
    ['ready', 'ready', 'status_ready'],
    ['ready', 'inactive', 'status_ready'],
  ]) {
    runtime = { depth_model: model, stream_depth: stream, encoder_ready: true }
    await poll()
    assert.equal(state.readiness[1].status, 'index.' + expected)
    assert.equal(state.encoderReady, true)
  }
  assert.equal(
    calls.filter((path) => path === './api/runtime-status').length,
    8,
  )
  assert.equal(calls.includes('./api/logs'), false)
})

test('subtitle save errors survive successful polls and unrelated application changes', async () => {
  const source = readFileSync(
    new URL('configs/tabs/Host3dSubtitleApps.vue', assets),
    'utf8',
  )
  let saved = false
  const page = vm.runInNewContext(
    source.slice(
      source.indexOf('const apps ='),
      source.indexOf('onMounted(()'),
    ) + '\n({ refresh, setEnabled, saveErrors, readError })',
    {
      ref,
      $t: (key) => key,
      getJson: async () => ({ apps: [] }),
      postJson: async () => ({ saved }),
    },
  )
  const change = (executable) =>
    page.setEnabled({ executable }, { target: { checked: true } })
  await change('player.exe')
  for (let i = 0; i < 3; ++i) await page.refresh()
  assert.equal(page.readError.value, '')
  assert.equal(
    page.saveErrors.value.get('player.exe'),
    'config.subtitle_apps_not_saved',
  )
  saved = true
  await change('browser.exe')
  assert.equal(page.saveErrors.value.size, 1)
  await change('player.exe')
  assert.equal(page.saveErrors.value.size, 0)
})
