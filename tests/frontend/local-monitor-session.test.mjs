import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import test from 'node:test'
import vm from 'node:vm'
import { computed, ref, shallowRef } from 'vue'
import { latestValueSender } from '../../src_assets/common/assets/web/latest-value.js'
import { sameDepth } from '../../src_assets/common/assets/web/stereo-depth.js'

const depth = (front, behind) => ({ front, behind, behind_limit: 1.7, screen_width: 0 })

// The card's own state with a host behind it that answers when `letThrough` is called.
function card() {
  const source = readFileSync(
    new URL('../../src_assets/common/assets/web/LocalMonitorSession.vue', import.meta.url),
    'utf8',
  )
  const sent = []
  const waiting = []
  const kept = { host: depth(5, 0), game: depth(3, 1) }
  const host = { kept, source: 'host', fail: false, sent }
  const state = () => ({ enabled: true, surface: 'ar_glasses', source: host.source, depth: kept[host.source] })
  const reply = answer => new Promise((resolve, reject) => waiting.push(() => answer(resolve, reject)))
  const parts = vm.runInNewContext(
    source.slice(source.indexOf('const status = ref(null)'), source.indexOf('const control = async action')) +
      '\n;({ status, depth, actionError, refresh, moveDepth, setScreenWidth })',
    {
      computed,
      ref,
      shallowRef,
      latestValueSender,
      sameDepth,
      props: { inventory: false },
      emit: () => {},
      $t: (key, { error } = {}) => (error ? `${key}: ${error}` : key),
      getJson: () => {
        const read = state()
        return reply(resolve => resolve(read))
      },
      postJson: (url, change) => {
        assert.equal(url, './api/local-monitor')
        sent.push({ ...change })
        return reply((resolve, reject) => {
          if (host.fail) return reject('refused')
          const { action, source: name, ...values } = change
          assert.ok(['depth', 'screen_width'].includes(action))
          kept[name] = { ...kept[name], ...values }
          resolve({ source: name, depth: kept[name] })
        })
      },
    },
  )
  const settle = () => new Promise(resolve => setTimeout(resolve, 30))
  const letThrough = async () => {
    waiting.splice(0).forEach(answer => answer())
    await settle()
  }
  const shown = () => `${parts.depth.value.front}/${parts.depth.value.behind}`
  return { ...parts, host, shown, letThrough, settle }
}

async function open() {
  const page = card()
  void page.refresh()
  await page.letThrough()
  return page
}

test('the numbers follow a hand at once and the host gets the first pair and then the newest', async () => {
  const { shown, host, moveDepth, letThrough } = await open()
  assert.equal(shown(), '5/0')
  void moveDepth({ front: 5, behind: 0 })
  void moveDepth({ front: 5.1, behind: 0 })
  void moveDepth({ front: 5.6, behind: 0 })
  void moveDepth({ front: 6.2, behind: 0 })
  assert.equal(shown(), '6.2/0')
  assert.deepEqual(host.sent, [{ action: 'depth', source: 'host', front: 5.1, behind: 0 }])
  await letThrough()
  assert.deepEqual([host.sent.length, host.sent.at(-1).front, shown()], [2, 6.2, '6.2/0'])
  await letThrough()
  assert.deepEqual([host.sent.length, host.kept.host.front, shown()], [2, 6.2, '6.2/0'])
})

test('a read that was under way while the depth moved does not bring the earlier one back', async () => {
  const { shown, refresh, moveDepth, letThrough, settle } = await open()
  void refresh()
  void moveDepth({ front: 6, behind: 0 })
  await settle()
  await letThrough()
  assert.equal(shown(), '6/0')
})

test('a depth the host refuses goes back to the known one and says why', async () => {
  const { shown, host, actionError, moveDepth, letThrough, settle } = await open()
  host.fail = true
  void moveDepth({ front: 6, behind: 0 })
  await settle()
  await letThrough()
  assert.deepEqual([shown(), actionError.value], ['5/0', 'stereo_depth.save_failed: refused'])
  host.fail = false
  void moveDepth({ front: 6, behind: 0 })
  await settle()
  await letThrough()
  assert.deepEqual([shown(), actionError.value], ['6/0', ''])
})

test('each source shows its own depth, and an answer for the other one changes nothing', async () => {
  const { shown, host, refresh, moveDepth, letThrough, settle } = await open()
  void moveDepth({ front: 6, behind: 0 })
  await settle()
  host.source = 'game'
  void refresh()
  await letThrough()
  assert.equal(shown(), '3/1')
  assert.equal(host.kept.host.front, 6)
  void moveDepth({ front: 4, behind: 1 })
  await settle()
  assert.deepEqual(host.sent.at(-1), { action: 'depth', source: 'game', front: 4, behind: 1 })
})

test('a new width brings the new limits of the host', async () => {
  const { status, host, setScreenWidth, letThrough } = await open()
  void setScreenWidth(2.4)
  assert.deepEqual(host.sent, [{ action: 'screen_width', source: 'host', screen_width: 2.4 }])
  await letThrough()
  assert.equal(status.value.depth.screen_width, 2.4)
})
