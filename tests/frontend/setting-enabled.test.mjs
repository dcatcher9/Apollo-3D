import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import test from 'node:test'
import vm from 'node:vm'
import { computed, reactive, ref } from 'vue'
import {
  settingEnabled,
  settingFlag,
} from '../../src_assets/common/assets/web/configs/settingEnabled.js'

test('switches accept complete host tokens and keep the original wire type', () => {
  for (const [on, off] of [
    [true, false],
    [1, 0],
    ['1', '0'],
    ['enabled', 'disabled'],
    ['on', 'off'],
    ['yes', 'no'],
    ['enable', 'disable'],
    ['true', 'false'],
  ]) {
    assert.equal(settingFlag(on).off, off)
    assert.equal(settingFlag(off).on, on)
    assert.equal(settingEnabled(on), true)
    assert.equal(settingEnabled(off, true), false)
  }
  assert.equal(settingEnabled(' YeS '), true)
  for (const value of [undefined, null, ''])
    assert.equal(settingEnabled(value, true), true)
  for (const value of ['10', '-1', '01', 'off1', 'not enabled', ['true'], {}]) {
    assert.equal(settingFlag(value), undefined)
    assert.equal(settingEnabled(value, true), false)
  }
})

test('checkbox follows model reloads and inverts both read and write for app options', () => {
  const source = readFileSync(
    new URL('../../src_assets/common/assets/web/Checkbox.vue', import.meta.url),
    'utf8',
  )
  const script = source.slice(
    source.indexOf('const model ='),
    source.indexOf('</script>'),
  )
  const model = ref(' YES ')
  const props = reactive({ class: '', inverseValues: false })
  const checked = vm.runInNewContext(script + '\nchecked', {
    computed,
    settingFlag,
    defineModel: () => model,
    defineProps: () => props,
    defineSlots: () => ({}),
  })
  assert.equal(checked.value, true)
  checked.value = false
  assert.equal(model.value, 'no')
  model.value = 0
  assert.equal(checked.value, false)
  checked.value = true
  assert.equal(model.value, 1)
  props.inverseValues = true
  model.value = true
  assert.equal(checked.value, false)
  checked.value = true
  assert.equal(model.value, false)
})
