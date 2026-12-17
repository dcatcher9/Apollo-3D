import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import test from 'node:test'
import vm from 'node:vm'
import { getOfflineSbsOverview } from '../../src_assets/common/assets/web/offline-sbs-api.js'
import { english } from '../frontend/english_messages.mjs'
import { ApiError } from '../../src_assets/common/assets/web/api.js'

const source = readFileSync(
  new URL(
    '../../src_assets/common/assets/web/OfflineConversionPage.vue',
    import.meta.url,
  ),
  'utf8',
)

function pageFactory(overrides = {}) {
  const script = source.slice(
    source.indexOf('const ACTIVE_STATUSES'),
    source.indexOf('</script>'),
  )
  const page = vm.runInNewContext(
    script.replace('export default', 'const page =') + '\npage',
    {
      AbortController,
      ApiError,
      getOfflineSbsOverview,
      window: { confirm: () => true },
      Navbar: {},
      OfflineNotice: {},
      OfflinePathPicker: {},
      ...overrides,
    },
    { timeout: 1000 },
  )
  return () => {
    const view = {
      ...page.data(),
      ...page.methods,
      beforeUnmount: page.beforeUnmount,
      $t: english,
    }
    for (const [name, get] of Object.entries(page.computed)) {
      Object.defineProperty(view, name, { get })
    }
    return view
  }
}

test(
  'the actual page replaces preparing metadata with terminal failure and leaves actions disabled',
  { timeout: 3000 },
  async (t) => {
    const view = pageFactory()()
    const preparing = { available: false, initializing: true }
    const failed = {
      available: false,
      initializing: false,
      error: 'fixture tool discovery failed',
    }
    const replies = [preparing, failed]
    t.mock.method(globalThis, 'fetch', async () => {
      const capabilities = replies.shift()
      return new Response(
        JSON.stringify({
          status: false,
          jobs: [],
          capabilities,
          error:
            capabilities.error || 'offline SBS job manager is initializing',
        }),
        { status: 503 },
      )
    })

    await view.loadJobs()
    assert.deepEqual(view.capabilities, preparing)
    assert.equal(view.apiError, '')
    assert.equal(view.startDisabledReason, 'Preparing offline conversion…')

    await view.loadJobs()
    assert.deepEqual(view.capabilities, failed)
    assert.equal(view.capabilities.initializing, false)
    assert.equal(view.apiError, failed.error)
    assert.equal(view.pollWarning, '')
    assert.equal(
      view.startDisabledReason,
      'Reconnect to the offline job manager before starting.',
    )
    assert.equal(view.initialLoading, false)
    assert.equal(view.refreshing, false)
    assert.equal(replies.length, 0)
  },
)

const capabilities = { available: true, codecs: ['hevc_nvenc'] }
const active = { id: 'working', state: 'running' }
const saved = {
  id: 'saved',
  state: 'interrupted',
  input_path: 'movie.mp4',
  output_path: 'movie-3d.mp4',
  codec: 'av1_nvenc',
  operation: 'convert',
}

test('one overview selects the active job and late responses cannot overwrite an explicit refresh', async () => {
  const requests = []
  const view = pageFactory({
    getOfflineSbsOverview: ({ signal }) =>
      new Promise((resolve) => requests.push({ resolve, signal })),
  })()
  const stale = view.loadJobs()
  await view.loadJobs(true)
  assert.equal(requests.length, 1)
  const fresh = view.loadJobs()
  assert.equal(requests[0].signal.aborted, true)
  requests[1].resolve({ capabilities, jobs: [saved, active] })
  await fresh
  requests[0].resolve({ capabilities, jobs: [] })
  await stale
  assert.equal(view.selectedJob, active)
  assert.equal(view.canStart, false)
  assert.equal(view.apiError, '')
  assert.equal(view.refreshing, false)
  assert.equal(requests.length, 2)
})

test('a late action on a disposed page cannot cancel polling in a new page', async () => {
  let finish
  const requests = []
  const mount = pageFactory({
    getOfflineSbsOverview: ({ signal }) =>
      new Promise((resolve) => requests.push({ resolve, signal })),
    createOfflineSbsJob: () =>
      new Promise((resolve) => {
        finish = resolve
      }),
  })
  const old = mount()
  Object.assign(old, { initialLoading: false, capabilities })
  const action = old.startJob()
  old.beforeUnmount()
  const current = mount()
  const poll = current.loadJobs()
  finish()
  await action
  assert.equal(requests.length, 1)
  assert.equal(requests[0].signal.aborted, false)
  current.beforeUnmount()
  assert.equal(requests[0].signal.aborted, true)
  requests[0].resolve({ capabilities, jobs: [active] })
  await poll
  assert.equal(current.selectedJob, null)
})

test('restart uses the saved codec, observes live streams and suppresses double submits', async () => {
  const calls = []
  const view = pageFactory({
    createOfflineSbsJob: async (settings) => calls.push(settings),
    getOfflineSbsOverview: async () => ({ capabilities, jobs: [active] }),
  })()
  Object.assign(view, { initialLoading: false, capabilities, jobs: [saved] })
  assert.equal(view.canStart, true)
  await view.restartJob(saved)
  view.capabilities = { codecs: ['av1_nvenc'], live_stream_active: true }
  await view.restartJob(saved)
  assert.equal(calls.length, 0)
  view.capabilities.live_stream_active = false
  assert.equal(view.canStart, false)
  assert.equal(view.restartDisabledReason, '')
  await Promise.all([view.restartJob(saved), view.restartJob(saved)])
  assert.equal(calls.length, 1)
  assert.equal(calls[0].codec, 'av1_nvenc')
  assert.equal(calls[0].output_name, 'movie-3d.mp4')
  assert.equal(view.selectedJob, active)
})

test('only clear accepts a missing job as success and reloads the catalog', async () => {
  let polls = 0
  const missing = async () => {
    throw new ApiError('gone', { status: 404 })
  }
  const view = pageFactory({
    getOfflineSbsOverview: async () => {
      polls++
      return { capabilities, jobs: [] }
    },
    clearOfflineSbsJob: missing,
    cancelOfflineSbsJob: missing,
  })()
  await view.cancelJob(active)
  assert.equal(view.actionError, 'gone')
  assert.equal(polls, 0)
  view.jobs = [saved]
  await view.clearJob(saved)
  assert.equal(view.actionError, '')
  assert.equal(view.selectedJob, null)
  assert.equal(polls, 1)
})

test('poll failures preserve the last catalog but suspend starts until recovery', async () => {
  let fail = true
  const view = pageFactory({
    getOfflineSbsOverview: async () => {
      if (fail) throw new Error('timeout')
      return { jobs: [], capabilities: { codecs: ['unknown', 'av1_nvenc'] } }
    },
  })()
  Object.assign(view, { initialLoading: false, capabilities, jobs: [saved] })
  await view.loadJobs(true)
  assert.equal(view.selectedJob, saved)
  assert.equal(view.pollWarning, 'timeout')
  assert.equal(view.canStart, false)
  fail = false
  await view.loadJobs(true)
  assert.equal(view.form.codec, 'av1_nvenc')
  assert.equal(view.canStart, true)
})

test('null, blank and nonnumeric progress fall through while zero stays valid', () => {
  const view = pageFactory()()
  const job = {
    processed_frames: null,
    total_frames: ' ',
    progress_percent: false,
    progress: { current: '5', total: 20, percent: null },
  }
  assert.equal(view.frameProgress(job), '5 / 20')
  assert.equal(view.progressPercent(job), 25)
  job.processed_frames = 0
  assert.equal(view.progressPercent(job), 0)
  assert.equal(view.frameProgress(job), '0 / 20')
})
