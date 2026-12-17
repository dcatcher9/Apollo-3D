import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import test from 'node:test'
import vm from 'node:vm'
import { english } from '../frontend/english_messages.mjs'
import { joinHostPath } from '../../src_assets/common/assets/web/offline-host-path.js'

const source = readFileSync(
  new URL(
    '../../src_assets/common/assets/web/OfflinePathPicker.vue',
    import.meta.url,
  ),
  'utf8',
)
const script = source.slice(
  source.indexOf('const OUTPUT_NAME_PATTERN'),
  source.indexOf('</script>'),
)

function pickers() {
  const requests = []
  const component = vm.runInNewContext(
    script.replace('export default', 'const picker =') + '\npicker',
    {
      AbortController,
      joinHostPath,
      OfflineNotice: {},
      browseOfflineSbsFiles({ path, signal }) {
        return new Promise((resolve, reject) =>
          requests.push({ path, signal, resolve, reject }),
        )
      },
    },
    { timeout: 1000 },
  )
  function create() {
    const view = {
      ...component.data(),
      ...component.methods,
      beforeUnmount: component.beforeUnmount,
      $t: english,
      $refs: {},
      $nextTick: async () => {},
      emitted: [],
      $emit(...args) {
        this.emitted.push(args)
      },
    }
    for (const [key, get] of Object.entries(component.computed)) {
      Object.defineProperty(view, key, { get })
    }
    return view
  }
  return { requests, create }
}

test('each path picker owns its request and unmount only cancels that picker', async () => {
  const { requests, create } = pickers()
  const a = create()
  const b = create()
  const first = a.navigatePicker('D:/first')
  const second = b.navigatePicker('D:/second')
  assert.equal(requests[0].signal.aborted, false)
  a.beforeUnmount()
  assert.equal(requests[0].signal.aborted, true)
  assert.equal(requests[1].signal.aborted, false)
  requests[0].resolve({ path: 'stale' })
  requests[1].resolve({ browse: { path: 'D:/second' } })
  await Promise.all([first, second])
  assert.equal(a.pickerCurrentPath, '')
  assert.equal(b.pickerCurrentPath, 'D:/second')
  assert.equal(b.pickerBusy, false)
})

test('an older response cannot replace the latest listing or end its busy state', async () => {
  const { requests, create } = pickers()
  const view = create()
  const first = view.navigatePicker('old')
  const second = view.navigatePicker('new')
  assert.equal(requests[0].signal.aborted, true)
  requests[0].reject(new Error('late old error'))
  await first
  assert.equal(view.pickerBusy, true)
  assert.equal(view.pickerError, '')
  requests[1].resolve({
    path: 'new',
    entries: [{ path: 'new/file', type: 'file' }],
  })
  await second
  assert.equal(view.pickerCurrentPath, 'new')
  assert.equal(view.pickerBusy, false)
  // A double click on a file: two clicks on it, then the double click.
  view.selectPickerEntry(view.pickerEntries[0], 0)
  view.selectPickerEntry(view.pickerEntries[0], 0)
  view.activatePickerEntry(view.pickerEntries[0])
  assert.deepEqual(view.emitted, [['input-chosen', 'new/file']])
})

test('a double click on a folder does not choose the file its listing puts under the pointer', async () => {
  const { requests, create } = pickers()
  const view = create()
  const opened = view.navigatePicker('D:/')
  requests[0].resolve({
    path: 'D:/',
    entries: [{ path: 'D:/Movies', name: 'Movies', type: 'directory' }],
  })
  await opened
  // The first click opens the folder, and its listing arrives before the second click.
  view.selectPickerEntry(view.pickerEntries[0], 0)
  requests[1].resolve({
    path: 'D:/Movies',
    entries: [{ path: 'D:/Movies/film.mkv', name: 'film.mkv', type: 'file' }],
  })
  await new Promise((resolve) => setTimeout(resolve))
  assert.equal(view.pickerCurrentPath, 'D:/Movies')
  // The browser sends the second click and the double click to the row that is there now.
  view.selectPickerEntry(view.pickerEntries[0], 0)
  view.activatePickerEntry(view.pickerEntries[0])
  assert.deepEqual(view.emitted, [])
  assert.equal(view.pickerSelectedPath, 'D:/Movies/film.mkv')
  // Choosing it on purpose still works.
  view.selectPickerEntry(view.pickerEntries[0], 0)
  view.activatePickerEntry(view.pickerEntries[0])
  assert.deepEqual(view.emitted, [['input-chosen', 'D:/Movies/film.mkv']])
})

test('output confirmation waits for the listing and checks names without regard to case', async () => {
  const { requests, create } = pickers()
  const view = create()
  view.resetPathPicker('output', 'Movie.MKV')
  view.$refs.pickerOutputName = {
    reportValidity: () => true,
    focus() {},
    select() {},
  }
  const loading = view.navigatePicker('D:/video')
  view.confirmPathPicker()
  assert.deepEqual(view.emitted, [])
  requests[0].resolve({
    path: 'D:/video',
    entries: [{ name: 'movie.mkv', type: 'file' }],
  })
  await loading
  assert.equal(view.pickerCanConfirm, false)
  view.confirmPathPicker()
  assert.equal(view.pickerError, english('offline_conversion.output_exists'))
  view.pickerOutputName = 'new.mkv'
  view.confirmPathPicker()
  assert.deepEqual(view.emitted, [['output-chosen', 'new.mkv']])
})

test('closing an output picker prevents stale focus after a late response', async () => {
  const { requests, create } = pickers()
  const view = create()
  let focused = 0
  view.$refs.pathPickerDialog = {
    open: true,
    showModal() {},
    close() {
      this.open = false
    },
  }
  view.$refs.pickerOutputName = {
    focus() {
      focused++
    },
    select() {},
  }
  const loading = view.openOutputPicker('out.mkv')
  view.closePathPicker()
  requests[0].resolve({ path: 'old' })
  await loading
  assert.equal(focused, 0)
  assert.equal(view.pickerBusy, false)
})
