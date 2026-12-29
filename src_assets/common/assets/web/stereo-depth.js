// The rules of the 3D depth control: what two numbers give on a screen, what a key asks for,
// which sentence explains the place reached, and where everything stands in the side view. Nothing
// here reads the page or the host, so a plain test can run every rule.
//
// Both numbers are percent of the picture's width. `front` is how far the nearest things of a scene
// come out of the screen, `behind` how far its background lies behind it.

/** The two ends as the drawing shows them, from left to right. */
export const ENDS = ['behind', 'front']

/** One press of minus or plus. */
export const STEP = 0.1

const clamp = (value, least, most) => Math.min(Math.max(value, least), most)
const otherEnd = end => (end === 'front' ? 'behind' : 'front')

/** The host keeps one decimal; a number that travelled as a 32 bit float reads 4.900000095. */
export const tenths = value => Math.round(value * 10 + 1e-7) / 10

export const sameDepth = (one, other) => one.front === other.front && one.behind === other.behind

// From here on a picture is strong on a screen of the reference width. A wider screen shows the
// same percentage further apart, so its mark comes earlier.
const STRONG_ON_REFERENCE = 6

/**
 * What a screen allows, from the depth in the host's reply: `total` for both ends together, `behind`
 * for the far end, `behindBecause` for what sets that limit, and `strong` for the place from which the
 * rail is amber, null on a small screen that has none. A screen of unknown width counts as the
 * reference.
 */
export function limitsOf({ screen_width: width, behind_limit, total_limit, behind_maximum, reference_width }) {
  const behind = tenths(behind_limit)
  const strong = (STRONG_ON_REFERENCE * reference_width) / (width || reference_width)
  return {
    total: total_limit,
    behind,
    behindBecause: !width ? 'unknown' : behind < tenths(behind_maximum) ? 'eyes' : 'maximum',
    strong: strong < total_limit - 0.05 ? clamp(strong, 1, total_limit - 0.1) : null,
  }
}

/** The furthest place of one end. */
export const mostOf = (end, limits) => (end === 'front' ? limits.total : limits.behind)

/**
 * The numbers a wish gives on this screen. The end moved last is never stuck: where both together
 * would pass the limit, the other one gives way, and `gaveWay` says so.
 */
export function fit(wish, moved, limits) {
  const other = otherEnd(moved)
  const place = clamp(tenths(wish[moved]), 0, mostOf(moved, limits))
  const room = tenths(limits.total - place)
  return {
    [moved]: place,
    [other]: clamp(tenths(Math.min(wish[other], room)), 0, mostOf(other, limits)),
    gaveWay: Math.min(wish[other], mostOf(other, limits)) > room + 0.049,
  }
}

/**
 * What a key asks for, or null for a key the control leaves alone. Up is always more; left and right
 * move the thing as the drawing shows it. End stops at the amber mark first.
 */
export function keyedValue(key, shift, end, value, limits) {
  const step = shift ? 5 * STEP : STEP
  const toTheRight = end === 'front' ? step : -step
  const change = {
    ArrowUp: step,
    ArrowDown: -step,
    PageUp: 5 * STEP,
    PageDown: -5 * STEP,
    ArrowRight: toTheRight,
    ArrowLeft: -toTheRight,
  }[key]
  if (change) return value + change
  if (key === 'Home') return 0
  if (key !== 'End') return null
  const mark = end === 'front' && limits.strong ? Math.floor(limits.strong * 10 + 1e-6) / 10 : 0
  return value < mark ? mark : mostOf(end, limits)
}

/** The one sentence under the numbers, as a message name: why a rail ends here, or what to do. */
export function noteOf({ front, behind, gaveWay }, limits) {
  if (front + behind >= limits.total - 1e-6) return gaveWay ? 'note_gives_way' : 'note_most'
  if (behind >= limits.behind - 1e-6) return `note_behind_${limits.behindBecause}`
  return limits.strong && front > limits.strong + 1e-6 ? 'note_strong' : 'note_hint'
}

/**
 * Metres from what was typed: 0 for an empty field, which means not known, and null for anything the
 * host refuses (`valid_screen_width` in src/stereo_depth.h).
 */
export function parseWidth(text) {
  // A Chinese or Japanese keyboard may write full-width digits, others a decimal comma.
  const typed = text.normalize('NFKC').trim().replace(',', '.')
  if (!typed) return 0
  const metres = Math.round(Number(typed) * 100) / 100
  return metres >= 0.2 && metres <= 30 ? metres : null
}

// The drawing's own units. The floor falls a little towards the viewer, by FALL from the screen to the
// nearest place there is, and things stand slanted on it, so that the row of them reads as depth.
const LEFT = 34
const RIGHT = 165
const HEIGHT = 274
const FLOOR = 198
const FALL = 19.2
const GRIPS_APART = 42

/**
 * The side view: the mountains, some trees and a person between the screen and the viewer, and below
 * them a rail with a grip for each end. `pixels` is the drawing's width on the page, 0 while it is
 * not known. A narrow drawing leaves out empty floor instead of making its letters smaller.
 */
export function sideView(depth, limits, pixels) {
  const { strong, total } = limits
  const shown = pixels || 560
  const width = clamp(shown / 0.55, 540, 880)
  const back = Math.max(1.9, limits.behind + 0.2)
  const scale = (width - LEFT - RIGHT) / (back + total + 0.15)
  const origin = LEFT + back * scale

  const at = (percent, dx = 0, dy = 0) => [origin + percent * scale + dx, FLOOR + (percent / total) * FALL + dy]
  const onRail = percent => at(percent, -9, 17)
  const outline = corners => corners.map(([x, y]) => `${x.toFixed(2)},${y.toFixed(2)}`).join(' ')
  const line = ([x1, y1], [x2, y2]) => ({ x1, y1, x2, y2 })
  const floor = (from, to) => outline([onRail(from), onRail(to), at(to, 104, -38), at(from, 104, -38)])

  const places = { mountains: -depth.behind, trees: (depth.front - depth.behind) / 2, person: depth.front }
  const things = Object.entries(places).map(([kind, percent]) => {
    const [x, y] = at(percent, 0, -122)
    return { kind, percent, transform: `matrix(1.04 -.38 0 1.22 ${x.toFixed(2)} ${y.toFixed(2)})` }
  })

  const grips = { behind: onRail(-depth.behind), front: onRail(depth.front) }
  const middle = (grips.behind[0] + grips.front[0]) / 2
  if (grips.front[0] - grips.behind[0] < GRIPS_APART) {
    grips.behind[0] = middle - GRIPS_APART / 2
    grips.front[0] = middle + GRIPS_APART / 2
  }

  return {
    viewBox: `0 0 ${width} ${HEIGHT}`,
    width,
    scale,
    label: (14 * width) / shown,
    tick: (11.5 * width) / shown,
    floorBehind: floor(-back, 0),
    floorFront: floor(0, total + 0.1),
    screen: outline([at(0), at(0, 104, -38), at(0, 104, -160), at(0, 0, -122)]),
    screenLabel: at(0, 58, -168),
    foot: line(at(0), onRail(0)),
    // What does not come out of the screen is seen through its glass.
    layers: [
      ...things.filter(thing => thing.percent < 0.03),
      { kind: 'screen' },
      ...things.filter(thing => thing.percent >= 0.03),
    ],
    rail: line(onRail(-limits.behind), onRail(total)),
    strongRail: strong && line(onRail(strong), onRail(total)),
    reach: line(onRail(-depth.behind), onRail(depth.front + 0.001)),
    strongReach: strong && depth.front > strong + 0.02 ? line(onRail(strong), onRail(depth.front)) : null,
    ticks: [2, 4, 6, 8, 10, 12].filter(percent => percent <= total).map(percent => ({ percent, at: onRail(percent) })),
    grips,
    // Left of here the floor belongs to the far end. The things stand to the right of the rail.
    middle: middle + 52,
  }
}
