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
