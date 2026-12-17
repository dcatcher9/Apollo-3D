import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import test from 'node:test'
import vm from 'node:vm'

const source = readFileSync(
  new URL('../../src_assets/common/assets/web/AppsPage.vue', import.meta.url),
  'utf8',
)
const script = source
  .slice(source.indexOf('const bundledCovers'), source.indexOf('</script>'))
  .replace('export default', 'globalThis.page =')

for (const reload of ['applied', 'deferred', 'failed']) {
  test(
    'save, reorder and delete reflect the saved catalog when reload is ' +
      reload,
    async () => {
      const alerts = [],
        paths = []
      const context = {
        desktopCover: '',
        desktopAltCover: '',
        steamCover: '',
        virtualDesktopCover: '',
        Navbar: {},
        Checkbox: {},
        PrepCommands: {},
        alert: (text) => alerts.push(text),
        confirm: () => true,
        postJson: async (path) => {
          paths.push(path)
          return { saved: true, status: reload === 'applied', reload }
        },
      }
      vm.runInNewContext(script, context)
      const page = context.page
      let reads = 0
      const view = {
        ...page.data(),
        ...page.methods,
        $t: (key) => key,
        loadApps: () => {
          reads++
        },
        editForm: { name: 'Desktop', 'image-path': '' },
      }
      await view.save()
      await view.saveOrder()
      await view.showDeleteForm({ uuid: 'app' })
      assert.deepEqual(paths, [
        './api/apps',
        './api/apps/reorder',
        './api/apps/delete',
      ])
      assert.equal(reads, 3)
      assert.deepEqual(
        alerts,
        reload === 'applied' ? [] : Array(3).fill('apps.reload_' + reload),
      )
    },
  )
}

test('an edited app gives every preparation command a boolean "elevated"', () => {
  const context = {
    desktopCover: '',
    desktopAltCover: '',
    steamCover: '',
    virtualDesktopCover: '',
    Navbar: {},
    Checkbox: {},
    PrepCommands: {},
  }
  vm.runInNewContext(script, context)
  const page = context.page
  const view = {
    ...page.data(),
    ...page.methods,
    $t: (key) => key,
    coverPreviewUrl: () => '',
  }
  // Written by hand or by an older version: the first row has no "elevated" at all.
  view.editApp({
    name: 'Game',
    uuid: 'app',
    'prep-cmd': [
      { do: 'a', undo: 'b' },
      { do: 'c', undo: '', elevated: true },
      { do: 'd', undo: '', elevated: 'true' },
    ],
  })
  assert.deepEqual(JSON.parse(JSON.stringify(view.editForm['prep-cmd'])), [
    { do: 'a', undo: 'b', elevated: false },
    { do: 'c', undo: '', elevated: true },
    { do: 'd', undo: '', elevated: true },
  ])
  view.editApp({ name: 'Plain', uuid: 'other' })
  assert.deepEqual(JSON.parse(JSON.stringify(view.editForm['prep-cmd'])), [])
})
