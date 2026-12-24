import assert from 'node:assert/strict'
import test from 'node:test'
import { latestValueSender } from '../../src_assets/common/assets/web/latest-value.js'

const gate = () => {
  let open
  const waiting = new Promise(resolve => {
    open = resolve
  })
  return { waiting, open }
}

test('alternating pad and Volume edits keep the final triplet during the cooldown', async () => {
  const sent = []
  const send = latestValueSender(async value => sent.push(value), 22)
  const first = { strength: 2, zero_adjustment: 0, volume_percent: 100 }
  const second = { ...first, volume_percent: 0 }
  const last = { ...second, strength: 3.5, zero_adjustment: 0.8 }
  await send(first)
  const pending = send(second)
  const done = send(last)
  await Promise.all([pending, done])
  assert.deepEqual(sent, [first, last])
})

test('a slider drag sends one request at a time and ends on the newest position', async () => {
  const sent = []
  const gates = []
  const send = latestValueSender(value => {
    sent.push(value)
    gates.push(gate())
    return gates.at(-1).waiting
  })
  const done = send(1.5)
  for (const value of [1.55, 1.6, 1.65, 2.2]) send(value)
  assert.deepEqual(sent, [1.5])
  gates[0].open()
  await Promise.resolve()
  await Promise.resolve()
  assert.deepEqual(sent, [1.5, 2.2])
  gates[1].open()
  await done
  assert.deepEqual(sent, [1.5, 2.2])
})

test('a position already sent is not sent twice, and a later move starts again', async () => {
  const sent = []
  const send = latestValueSender(async value => {
    sent.push(value)
  })
  await send(1.75)
  await send(1.8)
  assert.deepEqual(sent, [1.75, 1.8])
})

test('a failed request reaches the caller and does not block the next move', async () => {
  const sent = []
  let fail = true
  const send = latestValueSender(async value => {
    sent.push(value)
    if (fail) throw new Error('refused')
  })
  await assert.rejects(send(3), /refused/)
  fail = false
  await send(2)
  assert.deepEqual(sent, [3, 2])
})

test('a failed request still drains the newest queued position', async () => {
  const sent = []
  const send = latestValueSender(async value => {
    sent.push(value)
    if (value === 1.6) throw new Error('transient')
  })
  await Promise.all([send(1.6), send(1.9), send(2.2)])
  assert.deepEqual(sent, [1.6, 2.2])
})

test('failure of the final queued position rejects the drag without retrying', async () => {
  const sent = []
  const send = latestValueSender(async value => {
    sent.push(value)
    throw new Error(String(value))
  })
  await assert.rejects(Promise.all([send(1.6), send(2.2)]), /2\.2/)
  assert.deepEqual(sent, [1.6, 2.2])
})
