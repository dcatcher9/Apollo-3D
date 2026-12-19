import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { test } from 'node:test'
import vm from 'node:vm'
import { ref } from 'vue'
import { localDisplayFormFingerprint } from '../../src_assets/common/assets/web/configs/local-monitor-config.js'
import { english } from './english_messages.mjs'
import { preparationCommands, validPacketSize } from '../../src_assets/common/assets/web/configs/settings-values.js'

const web = new URL('../../src_assets/common/assets/web/', import.meta.url)
const source = readFileSync(new URL('ConfigPage.vue', web), 'utf8')
const methods = source.slice(source.indexOf('\n  computed: {'), source.indexOf('\n  mounted() {'))

function settings(overrides = {}) {
  const page = vm.runInNewContext('({' + methods + '})', {
    shutterMonitorSelected: () => false,
    validateLocalMonitorConfig: () => [],
    rememberLocalMonitorDevices() {},
    rememberLocalMonitorTimingLimits() {},
    validPacketSize,
    localDisplayFormFingerprint,
    location: { reload() {} },
    setTimeout() {},
    ...overrides,
  })
  return {
    ...page.methods,
    editRevision: 0,
    saving: false,
    otherDirty: true,
    get dirty() {
      return page.computed.dirty.call(this)
    },
    config: { global_prep_cmd: [], packetsize: 0 },
    tabs: [{ options: { packetsize: 0 } }],
    $t: english,
  }
}

test('only explicit true values give a preparation command administrator privileges', () => {
  const flags = [false, 'false', 0, '0', null, 'unknown', undefined, 'true', '1', 1, true]
  const commands = flags.map(elevated => ({ do: 'start', elevated }))
  for (const input of [commands, JSON.stringify(commands)]) {
    assert.deepEqual(
      preparationCommands(input).map(row => row.elevated),
      [false, false, false, false, false, false, false, true, true, true, true],
    )
  }
  assert.equal(commands[1].elevated, 'false')
})

test('unreadable preparation commands survive unrelated saves, empty rows stay editable', () => {
  const page = settings()
  for (const invalid of ['{', '{}', '[null]', '[{"do":123}]']) {
    page.config.global_prep_cmd = preparationCommands(invalid)
    assert.equal(page.serialize().global_prep_cmd, invalid)
  }
  page.config.global_prep_cmd = preparationCommands([{ do: '  ' }, { undo: 'stop', custom: 1 }])
  assert.equal(page.serialize().global_prep_cmd.length, 1)
  assert.equal(page.serialize().global_prep_cmd[0].custom, 1)
  assert.equal(page.config.global_prep_cmd.length, 2)
})

test('shared command editor inserts and removes rows in order with elevation off', () => {
  const source = readFileSync(new URL('PrepCommands.vue', web), 'utf8')
  const model = ref([{ do: 'first' }, { do: 'last' }])
  const editor = vm.runInNewContext(
    source.slice(source.indexOf('const commands ='), source.indexOf('</script>')) + '\n({ insert, remove })',
    { defineModel: () => model },
  )
  const before = model.value
  editor.insert(1)
  assert.equal(before.length, 2)
  assert.equal(model.value[1].elevated, false)
  editor.remove(0)
  assert.equal(model.value[0].do, '')
  assert.equal(model.value[1].do, 'last')
})

test('packet size validation and serialization agree at both bounds', () => {
  const page = settings()
  for (const size of [0, '0', '200', 65459]) {
    assert.ok(validPacketSize(size))
    page.config.packetsize = size
    assert.equal(page.serialize().packetsize, Number(size))
  }
  for (const size of [null, false, -1, 199, 201.5, '65460', '200tail', Infinity]) {
    assert.equal(validPacketSize(size), false)
    page.config.packetsize = size
    assert.equal(page.serialize().packetsize, 0)
  }
})

test('a second apply is suppressed and an edit during POST remains dirty without a restart', async () => {
  const requests = []
  let finish
  const page = settings({
    postJson(url, config) {
      requests.push({ url, config })
      return new Promise(resolve => {
        finish = resolve
      })
    },
  })
  const action = page.apply()
  await page.apply()
  assert.equal(requests.length, 1)
  assert.equal('packetsize' in requests[0].config, false)
  page.config.packetsize = 240
  page.markDirty()
  finish()
  await action
  assert.equal(requests.length, 1)
  assert.equal(page.saving, false)
  assert.equal(page.saved, false)
  assert.equal(page.dirty, true)
  assert.equal(page.restarted, false)
})

test('edits during monitor lookup cancel the pending save before it submits', async () => {
  let requests = 0
  const page = settings({
    shutterMonitorSelected: () => true,
    getJson: async () => ({}),
    postJson: async () => ++requests,
  })
  const action = page.save()
  page.markDirty()
  assert.equal(await action, false)
  assert.equal(requests, 0)
  assert.equal(page.saving, false)
})

test('apply reports lookup and submission errors, releases the lock and allows a retry', async () => {
  const requests = []
  let failure = 'lookup'
  const page = settings({
    shutterMonitorSelected: () => true,
    getJson: async () => {
      if (failure === 'lookup') throw new Error('lookup error')
      return {}
    },
    postJson: async url => {
      requests.push(url)
      if (failure === 'submit') throw new Error('submit error')
    },
  })
  for (failure of ['lookup', 'submit']) {
    await page.apply()
    assert.ok(page.configError.includes(failure + ' error'))
    assert.equal(page.saving, false)
    assert.equal(page.dirty, true)
    assert.equal(page.restarted, false)
  }
  failure = null
  await page.apply()
  assert.deepEqual(requests, ['./api/config', './api/config', './api/restart'])
  assert.equal(page.dirty, false)
  assert.equal(page.restarted, true)
})
