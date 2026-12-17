import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import test from 'node:test'
import vm from 'node:vm'

// Exercise the component methods with controlled HTTP completion order.
const source = readFileSync(
  new URL('../../src_assets/common/assets/web/PinPage.vue', import.meta.url),
  'utf8',
)
const script = source
  .slice(source.indexOf('const permissionMapping'), source.indexOf('</script>'))
  .replace('export default', 'globalThis.page =')

function setup(getJson) {
  const writes = []
  const context = {
    Navbar: {},
    ArGlasses: {},
    getJson,
    AbortController,
    clearTimeout,
    clearInterval,
    postJson: async (path, body) => {
      writes.push(body.uuid)
      return { status: true }
    },
  }
  vm.runInNewContext(script, context)
  const page = context.page
  const view = {
    ...page.data(),
    ...page.methods,
    i18n: { t: (key) => key },
    pairingActive: true,
    pairingClientId: 'reserved',
  }
  return { view, writes, unmount: () => page.beforeUnmount.call(view) }
}

test('only the reserved OTP device gets defaults after an initial list failure', async () => {
  let response
  const { view, writes } = setup(async () => {
    if (!response) throw new Error('offline')
    return { named_certs: response }
  })
  await view.refreshClients()
  response = [{ uuid: 'existing' }, { uuid: 'another-pair' }]
  await view.refreshClients(0)
  assert.deepEqual(writes, [])
  response.push({ uuid: 'reserved', name: 'Headset' })
  await view.refreshClients(0)
  assert.deepEqual(writes, ['reserved'])
  assert.equal(view.pairedDeviceName, 'Headset')
})

test('a delayed response cannot replace a newer list or complete an expired attempt', async () => {
  const reads = []
  const { view, writes } = setup(
    () => new Promise((resolve) => reads.push(resolve)),
  )
  const old = view.refreshClients(0)
  const latest = view.refreshClients(0)
  reads[1]({ named_certs: [{ uuid: 'newer' }] })
  await latest
  reads[0]({ named_certs: [{ uuid: 'reserved' }] })
  await old
  assert.equal(view.clients[0].uuid, 'newer')
  const expired = view.refreshClients(0)
  view.expirePairing()
  reads[2]({ named_certs: [{ uuid: 'reserved' }] })
  await expired
  assert.deepEqual(writes, [])
})

test('unmount invalidates a pending list read', async () => {
  let resolve
  const { view, writes, unmount } = setup(
    () =>
      new Promise((done) => {
        resolve = done
      }),
  )
  const pending = view.refreshClients(0)
  unmount()
  resolve({ named_certs: [{ uuid: 'reserved' }] })
  await pending
  assert.equal(view.clientsLoaded, false)
  assert.deepEqual(writes, [])
})

test('replacement and disposal cancel a pending client read', async () => {
  const signals = []
  const { view, unmount } = setup(
    (url, { signal }) =>
      new Promise((resolve, reject) => {
        signals.push(signal)
        signal.addEventListener('abort', () => reject(new Error('cancelled')))
      }),
  )
  const first = view.refreshClients(0)
  const second = view.refreshClients(0)
  assert.equal(signals[0].aborted, true)
  unmount()
  assert.equal(signals[1].aborted, true)
  await Promise.all([first, second])
})

test('an expired response cannot apply defaults before the countdown fires', async () => {
  const { view, writes } = setup(async () => ({
    named_certs: [{ uuid: 'reserved' }],
  }))
  await view.refreshClients(0, Date.now() - 1)
  assert.equal(view.pairingActive, false)
  assert.deepEqual(writes, [])
})

test('a device that was already paired completes the code without new-device defaults', async () => {
  let response = { named_certs: [{ uuid: 'existing', name: 'Headset' }] }
  const { view, writes } = setup(async () => response)
  await view.refreshClients(0)
  // The reserved identifier never appears for a certificate the host already knows.
  assert.equal(view.pairingActive, true)
  // A completion of another code is not this page's.
  response = {
    ...response,
    otp_paired: { client_id: 'another-code', uuid: 'existing' },
  }
  await view.refreshClients(0)
  assert.equal(view.pairingActive, true)
  response = {
    ...response,
    otp_paired: { client_id: 'reserved', uuid: 'existing' },
  }
  await view.refreshClients(0)
  assert.equal(view.pairingActive, false)
  assert.equal(view.pairedDeviceName, 'Headset')
  assert.deepEqual(writes, [])
})
