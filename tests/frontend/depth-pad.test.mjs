import assert from 'node:assert/strict'
import test from 'node:test'
import { depthPadPoint, depthPadPosition } from '../../src_assets/common/assets/web/depth-pad.js'

const limits = { strength_min: 1.5, strength_max: 3.5, zero_adjustment_min: -0.2, zero_adjustment_max: 0.8 }

test('the depth pad clamps at the edges and up moves the image closer', () => {
  assert.deepEqual(depthPadPosition(-1, 2, limits), { strength: 1.5, zero_adjustment: -0.2 })
  assert.deepEqual(depthPadPosition(1, 0, limits), { strength: 3.5, zero_adjustment: 0.8 })
  assert.deepEqual(depthPadPosition(0.25, 0.8, limits), { strength: 2, zero_adjustment: 0 })
  assert.deepEqual(depthPadPosition(0.27, 0.791, limits), { strength: 2.05, zero_adjustment: 0.01 })
})

test('every client pad step round-trips through its position on screen', () => {
  for (let col = 150; col <= 350; col += 5) {
    for (let row = -20; row <= 80; row++) {
      const value = { strength: col / 100, zero_adjustment: row / 100 }
      const { x, y } = depthPadPoint(value, limits)
      assert.deepEqual(depthPadPosition(x, y, limits), value)
    }
  }
})
