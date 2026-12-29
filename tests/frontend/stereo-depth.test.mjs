import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import test from 'node:test'
import vm from 'node:vm'
import { computed, ref, shallowReactive, watch } from 'vue'
import * as rules from '../../src_assets/common/assets/web/stereo-depth.js'

const { ENDS, STEP, fit, keyedValue, limitsOf, mostOf, noteOf, parseWidth, sideView, tenths } = rules
const common = { total_limit: 8, behind_maximum: 3.1, reference_width: 3.56 }
// What the host answers for screens of these widths in metres; 0 is unknown.
const limits = Object.fromEntries(
  [
    [0, 1.7],
    [0.6, 3.1],
    [2, 3.1],
    [2.4, 2.6],
    [3.56, 1.7],
    [5, 1.2],
    [30, 0.2],
  ].map(([width, behind_limit]) => [width, limitsOf({ ...common, screen_width: width, behind_limit })]),
)
const shown = (front, behind, moved, screen = limits[0]) => fit({ front, behind }, moved, screen)

test('a screen sets the far end, the reason for it and where strong begins', () => {
  assert.deepEqual(limits[0], { total: 8, behind: 1.7, behindBecause: 'unknown', strong: 6 })
  assert.deepEqual(limits[3.56], { ...limits[0], behindBecause: 'eyes' })
  assert.equal(limits[5].behind, 1.2)
  assert.equal(tenths(limits[5].strong), 4.3)
  // On a small screen nothing is too strong, and its far end has no reason but the range itself.
  assert.deepEqual(limits[2], { total: 8, behind: 3.1, behindBecause: 'maximum', strong: null })
  assert.equal(limits[0.6].strong, null)
  assert.equal(limits[2.4].behindBecause, 'eyes')
  assert.equal(limits[30].strong, 1)
  assert.deepEqual(
    ENDS.map(end => mostOf(end, limits[5])),
    [1.2, 8],
  )
})

test('the end moved last keeps its place and the other one gives way', () => {
  assert.deepEqual(shown(8, 0.1, 'behind'), { front: 7.9, behind: 0.1, gaveWay: true })
  assert.deepEqual(shown(8, 1.7, 'behind'), { front: 6.3, behind: 1.7, gaveWay: true })
  assert.deepEqual(shown(8, 1.7, 'front'), { front: 8, behind: 0, gaveWay: true })
  assert.deepEqual(shown(6.3, 1.7, 'front'), { front: 6.3, behind: 1.7, gaveWay: false })
  assert.deepEqual(shown(8, 0, 'front'), { front: 8, behind: 0, gaveWay: false })
})

test('no number leaves its range, and both read with one decimal', () => {
  assert.deepEqual(shown(9.7, -1, 'front'), { front: 8, behind: 0, gaveWay: false })
  assert.deepEqual(shown(-0.3, 9, 'behind'), { front: 0, behind: 1.7, gaveWay: false })
  assert.equal(tenths(4.900000095367432), 4.9)
  assert.equal(shown(5 + 3 * STEP, 0, 'front').front, 5.3)
  for (let step = 0; step <= 80; step++) {
    const front = tenths(step * STEP)
    const { behind } = shown(front, 3.1, 'front', limits[2])
    assert.equal(behind, tenths(Math.min(3.1, 8 - front)))
    assert.equal(String(behind).length <= 3, true, `${behind}`)
  }
})

test('a screen that is too wide for the far end shows less of it', () => {
  const wish = { front: 4, behind: 3 }
  assert.deepEqual(fit(wish, 'front', limits[2]), { ...wish, gaveWay: false })
  assert.deepEqual(fit(wish, 'front', limits[5]), { front: 4, behind: 1.2, gaveWay: false })
})

test('up is always more, left and right move the thing as the drawing shows it', () => {
  const press = (key, end, value, shift = false) => tenths(keyedValue(key, shift, end, value, limits[0]))
  assert.equal(press('ArrowUp', 'front', 5), 5.1)
  assert.equal(press('PageUp', 'front', 5.1), 5.6)
  assert.equal(press('ArrowRight', 'front', 5), 5.1)
  assert.equal(press('ArrowUp', 'behind', 1), 1.1)
  assert.equal(press('ArrowRight', 'behind', 1), 0.9)
  assert.equal(press('ArrowLeft', 'behind', 1, true), 1.5)
  assert.equal(press('Home', 'front', 5), 0)
  assert.equal(keyedValue('Tab', false, 'front', 5, limits[0]), null)
})

test('End stops where the amber part begins and then goes to the end of the rail', () => {
  const end = (which, value, screen) => keyedValue('End', false, which, value, screen)
  assert.equal(end('front', 5, limits[0]), 6)
  assert.equal(end('front', 6, limits[0]), 8)
  assert.equal(end('front', 2, limits[5]), 4.2)
  assert.equal(end('front', 5, limits[2]), 8)
  assert.equal(end('behind', 0, limits[5]), 1.2)
})

test('one sentence says why a rail ends or that a picture is strong', () => {
  const note = (front, behind, moved = 'front', screen = limits[0]) =>
    noteOf(shown(front, behind, moved, screen), screen)
  assert.equal(note(5, 0), 'note_hint')
  assert.equal(note(6, 0), 'note_hint')
  assert.equal(note(6.1, 0), 'note_strong')
  assert.equal(note(7, 0, 'front', limits[2]), 'note_hint')
  assert.equal(note(8, 0), 'note_most')
  assert.equal(note(8, 1.7, 'behind'), 'note_gives_way')
  assert.equal(note(5, 1.7, 'behind'), 'note_behind_unknown')
  assert.equal(note(4, 1.2, 'behind', limits[5]), 'note_behind_eyes')
  assert.equal(note(4, 3.1, 'behind', limits[2]), 'note_behind_maximum')
})

test('a width is metres, empty when it is not known, and refused outside of what the host takes', () => {
  assert.deepEqual(
    ['', '  ', '2.4', '2,4', ' ２．４ ', '0.6', '2.456', '30'].map(parseWidth),
    [0, 0, 2.4, 2.4, 2.4, 0.6, 2.46, 30],
  )
  for (const text of ['0', '0.1', '30.1', '-2', '27 in', '1,2,3', 'e']) assert.equal(parseWidth(text), null, text)
})

const near = (value, wanted, off = 1e-6) => assert.ok(Math.abs(value - wanted) < off, `${value} instead of ${wanted}`)

test('the side view puts the two things and their grips where the numbers say', () => {
  const flat = sideView({ front: 0, behind: 0 }, limits[0], 640)
  const deep = sideView({ front: 5, behind: 1.7 }, limits[0], 640)
  near(deep.grips.front[0] - deep.foot.x2, 5 * deep.scale)
  near(deep.foot.x2 - deep.grips.behind[0], 1.7 * deep.scale)
  near(deep.reach.x1, deep.grips.behind[0])
  // At 0 and 0 both grips can still be seen and pulled.
  near(flat.grips.front[0] - flat.grips.behind[0], 42)
  // The screen hides nothing that has come out of it, and covers what lies behind it.
  assert.deepEqual(
    deep.layers.map(layer => layer.kind),
    ['mountains', 'screen', 'trees', 'person'],
  )
  assert.equal(flat.layers.at(-1).kind, 'screen')
  const ticks = side => side.ticks.map(tick => tick.percent)
  assert.deepEqual(ticks(deep), [2, 4, 6, 8])
  // Host 3D goes further than Game 3D, on a floor of the same length.
  const longer = sideView({ front: 12, behind: 0 }, { ...limits[0], total: 12 }, 640)
  assert.deepEqual(ticks(longer), [2, 4, 6, 8, 10, 12])
  near(longer.grips.front[0], longer.rail.x2)
  assert.equal(longer.width, deep.width)
})

test('the amber part lies over the end of the rail and over the reach only beyond its mark', () => {
  const at = (front, screen) => sideView({ front, behind: 0 }, screen, 640)
  const strong = at(7, limits[0])
  near(strong.strongReach.x1, strong.strongRail.x1)
  near(strong.strongReach.x2, strong.reach.x2, 0.1)
  near(strong.strongRail.x2, strong.rail.x2)
  assert.equal(at(6, limits[0]).strongReach, null)
  assert.equal(at(8, limits[2]).strongRail, null)
  assert.equal(at(8, limits[2]).strongReach, null)
})

test('the numbers under the rail are not cut, however long the rail is', () => {
  for (const total of [8, 12, 20]) {
    const side = sideView({ front: 5, behind: 0 }, { ...limits[0], total }, 640)
    const height = Number(side.viewBox.split(' ')[3])
    assert.ok(side.ticks.every(tick => tick.at[1] + 37 <= height), `${total}`)
  }
})

test('a narrow drawing keeps the size of its letters and everything inside', () => {
  for (const pixels of [0, 260, 343, 480, 700, 1200]) {
    const side = sideView({ front: 8, behind: 0 }, limits[2], pixels)
    const onPage = side.label * ((pixels || 560) / side.width)
    assert.equal(Math.round(onPage * 1000) / 1000, 14, `${pixels}`)
    assert.ok(side.rail.x1 > 0 && side.rail.x2 < side.width - 100, `${pixels}`)
    assert.ok(!JSON.stringify(side).includes('NaN') && !JSON.stringify(side).includes('null,null'))
  }
})

// The hand on the drawing, the buttons and the keys, without a page: a drawing 640 pixels wide whose
// owner takes over every change at once.
function control(depth = {}) {
  const source = readFileSync(
    new URL('../../src_assets/common/assets/web/StereoDepthControl.vue', import.meta.url),
    'utf8',
  )
  const props = shallowReactive({
    depth: {
      ...common,
      front: 5,
      behind: 0,
      front_default: 5,
      behind_default: 0,
      behind_limit: 1.7,
      screen_width: 0,
      ...depth,
    },
    disabled: false,
  })
  const moves = []
  const widths = []
  const emit = (name, value) => {
    if (name === 'width') return widths.push(value)
    moves.push(`${value.front}/${value.behind}`)
    props.depth = { ...props.depth, ...value }
  }
  const parts = vm.runInNewContext(
    source.slice(source.indexOf('const limits = computed'), source.indexOf('</script>')) +
      `
;({ view, initial, note, drawing, pixels, side, grips, hot, select, takeHold, pullOn, endPull, stepButton, pressKey,
  typedWidth, widthWrong, typeWidth, saveWidth })`,
    {
      ...rules,
      computed,
      ref,
      watch,
      onBeforeUnmount: () => {},
      $t: key => key,
      props,
      emit,
      ResizeObserver: class {
        observe() {}
        disconnect() {}
      },
    },
  )
  parts.pixels.value = 640
  parts.drawing.value = { getBoundingClientRect: () => ({ left: 0, width: 640 }), setPointerCapture: () => {} }
  for (const end of ENDS) parts.grips[end] = { focus: () => {} }
  const event = (clientX, end) => ({
    button: 0,
    buttons: 1,
    pointerId: 1,
    isPrimary: true,
    pointerType: 'touch',
    clientX,
    target: { closest: () => (end ? { dataset: { end } } : null) },
  })
  const shown = () => `${parts.view.value.front}/${parts.view.value.behind}`
  const percent = (parts.side.value.scale * 640) / parts.side.value.width
  return { ...parts, props, moves, widths, event, shown, percent }
}

test('a hand moves the end it took by its own way and not by a tremble', () => {
  const { shown, moves, hot, takeHold, pullOn, endPull, event, percent } = control()
  takeHold(event(300, 'front'))
  pullOn(event(305))
  endPull(event(305))
  assert.deepEqual([shown(), moves.length], ['5/0', 0])

  takeHold(event(300, 'front'))
  pullOn(event(300 + 6 + percent))
  assert.deepEqual([shown(), hot.value], ['6/0', 'front'])
  // A second finger neither moves it nor ends it.
  const second = { ...event(0, 'behind'), pointerId: 2, isPrimary: false }
  takeHold(second)
  pullOn(second)
  endPull(second)
  assert.equal(shown(), '6/0')
  pullOn(event(300 + 6 + 2 * percent))
  assert.equal(shown(), '7/0')
  pullOn(event(300 + 6 + percent))
  endPull(event(0))
  // To the left the mountains go further back, and there is no need to hit them exactly.
  takeHold(event(20))
  pullOn(event(20 - 6 - percent))
  endPull(event(20))
  assert.equal(shown(), '6/1')
  takeHold(event(600))
  assert.equal(hot.value, 'front')
  // A hand whose end was never told does not block the next one.
  takeHold({ ...event(300, 'behind'), pointerId: 3 })
  assert.equal(hot.value, 'behind')
  assert.deepEqual(moves, ['6/0', '7/0', '6/0', '6/1'])
})

test('an end that gave way comes back while the same hand holds, and a sentence says so', () => {
  const { shown, note, takeHold, pullOn, event, percent } = control({ behind: 1.7 })
  takeHold(event(300, 'front'))
  pullOn(event(300 + 6 + 2 * percent))
  assert.deepEqual([shown(), note.value], ['7/1', 'stereo_depth.note_gives_way'])
  pullOn(event(300 + 6))
  assert.deepEqual([shown(), note.value], ['5/1.7', 'stereo_depth.note_behind_unknown'])
})

test('a hand is gone when its button came up elsewhere or the control was switched off', () => {
  const { props, shown, takeHold, pullOn, event, percent } = control()
  takeHold(event(300, 'front'))
  pullOn(event(300 + 6 + percent))
  pullOn({ ...event(500), buttons: 0 })
  pullOn(event(500))
  assert.equal(shown(), '6/0')
  takeHold(event(300, 'front'))
  props.disabled = true
  pullOn(event(500))
  props.disabled = false
  pullOn(event(500))
  assert.equal(shown(), '6/0')
})

test('minus, plus and the keys make one step, stop at the end and leave a control alone that is off', () => {
  const { props, shown, moves, stepButton, pressKey } = control({ front: 7.9 })
  const plus = () => stepButton('front', 1)
  plus().onClick()
  assert.deepEqual([shown(), plus()['aria-disabled']], ['8/0', true])
  plus().onClick()
  assert.deepEqual(moves, ['8/0'])
  stepButton('behind', 1).onClick()
  assert.equal(shown(), '7.9/0.1')
  const press = (key, end) => {
    let taken = false
    pressKey({ key, preventDefault: () => (taken = true) }, end)
    return taken
  }
  assert.ok(press('ArrowLeft', 'behind'))
  assert.equal(shown(), '7.8/0.2')
  assert.ok(press('Home', 'front'))
  assert.equal(shown(), '0/0.2')
  assert.equal(press('Tab', 'front'), false)
  props.disabled = true
  plus().onClick()
  press('ArrowUp', 'front')
  assert.equal(shown(), '0/0.2')
})

test('Default takes both ends back, also on a screen with another default', () => {
  const { shown, initial, select, moves } = control({ behind: 1.2, behind_limit: 0.8, front_default: 2.5 })
  assert.equal(shown(), '5/0.8')
  select(initial.value, 'front')
  assert.deepEqual([shown(), moves], ['2.5/0', ['2.5/0']])
})

test('a width goes out in metres once it is one, and stands as typed until the host has it', () => {
  const { props, widths, typedWidth, widthWrong, typeWidth, saveWidth } = control({ screen_width: 2.4 })
  const type = value => {
    typeWidth({ target: { value } })
    saveWidth({ target: { value } })
  }
  type('90')
  assert.deepEqual([widthWrong.value, widths], [true, []])
  type('2,4')
  assert.deepEqual([widthWrong.value, widths], [false, []])
  type('2,9')
  assert.deepEqual([typedWidth.value, widths], ['2,9', [2.9]])
  props.depth = { ...props.depth, screen_width: 2.9 }
  return Promise.resolve().then(() => assert.equal(typedWidth.value, null))
})

test('English and Chinese have every text of the control, with the same values in it', () => {
  const values = language => {
    const file = new URL(`../../src_assets/common/assets/web/public/assets/locale/${language}.json`, import.meta.url)
    const texts = Object.entries(JSON.parse(readFileSync(file, 'utf8')).stereo_depth)
    return Object.fromEntries(texts.map(([key, text]) => [key, text.match(/\{\w+\}/g)]))
  }
  for (const language of ['en_GB', 'en_US', 'zh', 'zh_TW']) assert.deepEqual(values(language), values('en'), language)
})
