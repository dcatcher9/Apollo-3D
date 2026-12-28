import assert from 'node:assert/strict'
import test from 'node:test'
import {
  localMonitorFingerprint,
  localDisplayNeedsRestart,
  localDisplayFormFingerprint,
  migrateLocalDisplaySurface,
  rememberLocalMonitorDevices,
  rememberLocalMonitorTimingLimits,
  validateLocalMonitorConfig,
} from '../../src_assets/common/assets/web/configs/local-monitor-config.js'
import { english } from './english_messages.mjs'

// Representative /api/local-monitor profile; product validation must consume this metadata.
const timing = Object.freeze({
  protocol: 6,
  min_delay_us: 100,
  max_delay_us: 32767,
  min_duration_base_us: 320,
  max_duration_us: 32767,
  min_signal_spacing_us: 30,
  max_signal_spacing_us: 803,
  max_window_us: 32767,
  min_period_tail_base_us: 320,
})
const config = Object.freeze({
  local_display_surface: 'shutter_monitor',
  local_monitor_display_id: 'test-physical-monitor',
  local_monitor_mode: 'host',
  local_monitor_emitter_port: 'COM7',
  local_monitor_ir_protocol: 6,
  local_monitor_frame_delay_us: 500,
  local_monitor_frame_duration_us: 2000,
  local_monitor_signal_spacing_us: 30,
  local_monitor_eye_repeats: 1,
})
// The validator returns message descriptors; the page shows their en text the same way.
const messages = errors => errors.map(error => english(error.key, error.params))
const validate = (draft = {}, rate = 120000, profile = timing) =>
  messages(validateLocalMonitorConfig({ ...config, ...draft }, rate, profile))
const feedbackError = errors => errors.some(error => error.includes('no time for current-eye presentation feedback'))

test('does not block Save on the 3D source, which Save replaces with the live choice', () => {
  assert.deepEqual(validate({ local_monitor_mode: 'hand-edited' }), [])
  assert.deepEqual(validate({ local_monitor_mode: undefined }), [])
})

test('rejects the profile that previously passed both firmware interval checks', () => {
  const errors = validate({ local_monitor_frame_duration_us: 7800 })
  assert.equal(errors.length, 1)
  assert(feedbackError(errors))
  assert(errors[0].includes('8650 µs'))
  assert(errors[0].includes('8333 µs eye interval'))
})

test('requires a strictly positive feedback budget without inventing a minimum cutoff', () => {
  assert.deepEqual(validate({ local_monitor_frame_duration_us: 7482 }), []) // 1 µs remains.
  assert(feedbackError(validate({ local_monitor_frame_duration_us: 7483 }))) // 0 µs remains.
  assert(feedbackError(validate({ local_monitor_frame_duration_us: 7484 }))) // Negative budget.
  assert.deepEqual(validate(), [])
  assert.deepEqual(validate({}, 330000), []) // Existing defaults retain their 180 µs budget.
})

test('uses native tail metadata, rounded eye intervals and the configured repeat count', () => {
  const changedTail = { ...timing, min_period_tail_base_us: 420 }
  assert.deepEqual(validate({ local_monitor_frame_duration_us: 7382 }, 120000, changedTail), [])
  assert(feedbackError(validate({ local_monitor_frame_duration_us: 7383 }, 120000, changedTail)))
  assert.deepEqual(validate({ local_monitor_frame_duration_us: 7491 }, 119880), [])
  assert(feedbackError(validate({ local_monitor_frame_duration_us: 7492 }, 119880)))
  const repeated = {
    local_monitor_eye_repeats: 2,
    local_monitor_frame_duration_us: 5210,
  }
  assert.deepEqual(validate(repeated, 330000), []) // 6061 µs interval, 1 µs remains.
  assert(feedbackError(validate({ ...repeated, local_monitor_frame_duration_us: 5211 }, 330000)))
})

test('a window may reach into the next eye interval while the host can hold its command back', () => {
  // 120 Hz with long blanking: a picture is complete 8333 µs after its boundary and held 2.7 ms.
  const late = {
    local_monitor_frame_delay_us: 7770,
    local_monitor_frame_duration_us: 2300,
  }
  assert.deepEqual(validate(late), [])
  // Emitter delay 8333 - 2300 - 350 - 1000 = 4683 µs; the host may hold at most 4166 µs.
  assert.deepEqual(validate({ ...late, local_monitor_frame_delay_us: 8849 }), [])
  assert(
    validate({ ...late, local_monitor_frame_delay_us: 8850 }).some(error =>
      error.startsWith('Shutter delay plus duration'),
    ),
  )
  // A window too long to leave the emitter any delay cannot be moved by the host either.
  assert.notDeepEqual(
    validate({
      local_monitor_frame_delay_us: 900,
      local_monitor_frame_duration_us: 7700,
    }),
    [],
  )
  // The first delay that no longer fits its own interval is already held by the host.
  assert.deepEqual(
    validate({
      local_monitor_frame_delay_us: 5683,
      local_monitor_frame_duration_us: 2300,
    }),
    [],
  )
  assert.deepEqual(
    validate({
      local_monitor_frame_delay_us: 5682,
      local_monitor_frame_duration_us: 2300,
    }),
    [],
  )
})

test('retains distinct firmware, pulse-tail and missing-metadata errors', () => {
  assert(validate({ local_monitor_signal_spacing_us: 29 }).some(error => error.includes('IR signal spacing')))
  assert(
    validate(
      {
        local_monitor_frame_delay_us: 16000,
        local_monitor_frame_duration_us: 16768,
      },
      60000,
    ).some(error => error.includes('must not exceed 32767')),
  )
  const tail = validate({ local_monitor_frame_duration_us: 8100 })
  assert(tail.some(error => error.startsWith('Shutter delay plus duration')))
  assert(tail.some(error => error.startsWith('Shutter duration plus the emitter close-pulse margin')))
  assert(!feedbackError(tail)) // Existing precise errors already explain these violations.
  assert(validate({}, 120000, {}).some(error => error.includes('limits are unavailable')))
  assert.deepEqual(validate({ local_monitor_frame_duration_us: 7800 }, NaN), []) // Driver checks an unknown rate.
})

test('the global Save metadata cache applies the same check without mounting the monitor tab', () => {
  rememberLocalMonitorDevices([{ id: config.local_monitor_display_id, refresh_millihz: 120000 }])
  rememberLocalMonitorTimingLimits([timing])
  assert.deepEqual(validateLocalMonitorConfig({ ...config }), [])
  assert(
    feedbackError(
      messages(
        validateLocalMonitorConfig({
          ...config,
          local_monitor_frame_duration_us: 7800,
        }),
      ),
    ),
  )
  assert.deepEqual(
    validateLocalMonitorConfig({
      ...config,
      local_monitor_frame_duration_us: 7482,
    }),
    [],
  )
})

test('accepts only COM ports, by the same rule as the native driver', () => {
  const portError = errors => errors.some(error => error.includes('must be a COM port'))
  for (const port of ['COM1', 'com4', 'COM65535', String.raw`\\.\COM12`]) {
    assert.equal(portError(validate({ local_monitor_emitter_port: port })), false, port)
  }
  for (const port of ['LPT1', 'ttyUSB0', 'COM0', 'COM65536', 'COM', 'COM4 ', 'COM4x', 'XCOM4']) {
    assert.equal(portError(validate({ local_monitor_emitter_port: port })), true, port)
  }
})

test('the running-settings fingerprint ignores value types and unrelated keys', () => {
  const form = { ...config, local_monitor_flip_eyes: 'disabled', unrelated: 1 }
  const running = {
    ...config,
    local_monitor_flip_eyes: 'disabled',
    local_monitor_ir_protocol: '6',
  }
  assert.equal(localMonitorFingerprint(form), localMonitorFingerprint(running))
  assert.notEqual(
    localMonitorFingerprint(form),
    localMonitorFingerprint({ ...running, local_monitor_frame_delay_us: 501 }),
  )
})

test('a live 3D source switch leaves the running-settings fingerprint unchanged', () => {
  const form = { ...config, local_monitor_mode: 'host' }
  assert.equal(localMonitorFingerprint(form), localMonitorFingerprint({ ...form, local_monitor_mode: 'game' }))
})

test('only a chosen shutter monitor is validated', () => {
  for (const surface of ['off', 'ar_glasses', undefined]) {
    assert.deepEqual(
      validateLocalMonitorConfig(
        {
          ...config,
          local_display_surface: surface,
          local_monitor_emitter_port: '',
        },
        120000,
        timing,
      ),
      [],
    )
  }
  assert.deepEqual(
    messages(validateLocalMonitorConfig({ ...config, local_monitor_emitter_port: '' }, 120000, timing)),
    ['Select the emitter COM port.'],
  )
})

test('the earlier monitor switch becomes the surface choice once', () => {
  assert.deepEqual(migrateLocalDisplaySurface({ local_monitor_enabled: 'enabled' }), {
    local_display_surface: 'shutter_monitor',
  })
  assert.deepEqual(migrateLocalDisplaySurface({ local_monitor_enabled: 'disabled' }), {})
  assert.deepEqual(
    migrateLocalDisplaySurface({
      local_monitor_enabled: 'enabled',
      local_display_surface: 'off',
    }),
    { local_display_surface: 'off' },
  )
})

test('changing the surface changes the running-settings fingerprint, the earlier switch does not', () => {
  assert.notEqual(
    localMonitorFingerprint(config),
    localMonitorFingerprint({ ...config, local_display_surface: 'ar_glasses' }),
  )
  assert.equal(
    localMonitorFingerprint(config),
    localMonitorFingerprint({ ...config, local_monitor_enabled: 'enabled' }),
  )
})

test('live adjustments and inactive hardware do not block starting local 3D', () => {
  const live = {
    local_monitor_host_depth_front: '6.0',
    local_monitor_host_depth_behind: '0.0',
    local_monitor_screen_width: '0.6',
    local_monitor_mode: 'game',
  }
  const ar = { local_display_surface: 'ar_glasses', local_ar_virtual_display_only: 'enabled' }
  assert.equal(
    localDisplayNeedsRestart({ ...config, ...ar, ...live, local_monitor_display_id: 'old' }, ar, false),
    false,
  )
  assert.equal(
    localDisplayNeedsRestart(
      { ...config, ...live, local_ar_virtual_display_only: 'disabled', local_monitor_eye_repeats: '1' },
      config,
      false,
    ),
    false,
  )
  assert.equal(localDisplayNeedsRestart({ ...ar, local_ar_virtual_display_only: 'on' }, ar, false), false)
  assert.equal(localDisplayNeedsRestart({ ...ar, local_ar_virtual_display_only: 'disabled' }, ar, false), true)
  assert.equal(localDisplayNeedsRestart({ ...config, local_monitor_emitter_port: 'COM4' }, config, false), true)
  assert.equal(localDisplayNeedsRestart(ar, config, false), true)
})

test('hosts without AR layout reporting only prompt on a change', () => {
  const old = { local_display_surface: 'ar_glasses' }
  const draft = { ...old, local_ar_virtual_display_only: 'disabled' }
  assert.equal(localDisplayNeedsRestart(draft, old, false), false)
  assert.equal(localDisplayNeedsRestart(draft, old, true), true)
  assert.equal(localDisplayNeedsRestart(config, old, false), true)
})

test('reverting a surface clears dirty state while retaining edits to inactive hardware', () => {
  const ar = { ...config, local_display_surface: 'ar_glasses' }
  const saved = localDisplayFormFingerprint(ar)
  const draft = { ...ar, local_display_surface: 'shutter_monitor' }
  assert.notEqual(localDisplayFormFingerprint(draft), saved)
  draft.local_display_surface = 'ar_glasses'
  assert.equal(localDisplayFormFingerprint(draft), saved)
  draft.local_monitor_emitter_port = 'COM4'
  assert.notEqual(localDisplayFormFingerprint(draft), saved)
  const changed = localMonitorFingerprint(draft) !== localMonitorFingerprint(ar)
  assert.equal(changed, false)
  assert.equal(localDisplayNeedsRestart(draft, ar, changed), false)
  assert.equal(localDisplayNeedsRestart(draft, { ...ar, local_ar_virtual_display_only: 'enabled' }, changed), false)
})
