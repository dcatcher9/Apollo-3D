import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { test } from 'node:test'
import vm from 'node:vm'
import { english } from './english_messages.mjs'

const source = readFileSync(new URL('../../src_assets/common/assets/web/Game3dSetup.vue', import.meta.url), 'utf8')

// The card's computed values for what the host reports, without a Vue app.
function card(setup) {
  const component = vm.runInNewContext(
    source
      .slice(source.indexOf('export default {'), source.indexOf('</script>'))
      .replace('export default', 'globalThis.component =') + '\ncomponent',
  )
  const state = {
    ...component.data(),
    $t: english,
    setup: {
      detected: true,
      active: true,
      game_name: 'Example',
      executable: 'D:\\Games\\Example\\Example.exe',
      kind: 'addon',
      native: true,
      text_helper: false,
      chosen: false,
      state: 'current',
      detail: '',
      reshade_present: true,
      install_script: 'C:\\Host\\tools\\reshade\\install.ps1',
      runtime_install_script: 'C:\\Host\\tools\\reshade\\install-runtime.ps1',
      identity: '0011',
      ...setup,
    },
  }
  for (const [key, get] of Object.entries(component.computed)) Object.defineProperty(state, key, { get })
  return state
}

test('a 64-bit text game keeps the commands that make it an add-on game', () => {
  for (const state of ['ready_to_install', 'declined', 'converting', 'approved']) {
    const text = card({ kind: 'text_hook', reshade_present: false, state })
    assert.equal(text.showManualSetup, true, state)
    assert.equal(text.showRuntimeFallback, true, state)
    assert.equal(
      text.installCommand,
      "& 'C:\\Host\\tools\\reshade\\install.ps1' -GameExecutable 'D:\\Games\\Example\\Example.exe' -AllowRunningGame",
    )
    // A 32-bit game can never run the add-on.
    assert.equal(card({ kind: 'text_hook', native: false, state }).showManualSetup, false, state)
  }
  assert.equal(card({ kind: 'text_hook', state: 'anti_cheat', identity: undefined }).showManualSetup, false)
})

test('an older ReShade is named with the upgrade command beside the state of the game', () => {
  const old = card({ reshade_version: '6.8.0', reshade_outdated: true })
  assert.equal(old.reshadeOutdated, true)
  assert.equal(old.status.label, 'Add-on up to date')
  assert.equal(
    `${old.runtimeInstallCommand} -Upgrade`,
    "& 'C:\\Host\\tools\\reshade\\install-runtime.ps1' -GameExecutable 'D:\\Games\\Example\\Example.exe' -Upgrade",
  )
  assert.equal(card({ reshade_version: '6.9.1', reshade_outdated: false }).reshadeOutdated, false)
  assert.equal(card({ reshade_outdated: true, state: 'declined' }).reshadeOutdated, false)
  // The command for a fresh folder refuses one that has a ReShade.
  assert.equal(card({ state: 'unavailable', reshade_present: true }).showRuntimeFallback, false)
  assert.equal(card({ state: 'unavailable', reshade_present: false }).showRuntimeFallback, true)
})

test('a game converted for want of its own 3D shows the reason and asks nothing', () => {
  const converted = card({ kind: 'text_hook', state: 'converting', detail: 'Why.', identity: undefined })
  assert.equal(converted.status.label, 'Converting')
  assert.equal(converted.status.description, 'Why.')
  assert.equal(converted.canDecide, false)
  assert.equal(converted.showManualSetup, false)
})

test('an add-on that the running game has not loaded is no success', () => {
  const missing = card({ state: 'not_loaded' })
  assert.equal(missing.status.label, 'Add-on not loaded')
  assert.equal(missing.status.tone, 'warning')
  assert.equal(missing.canDecide, false)
})
