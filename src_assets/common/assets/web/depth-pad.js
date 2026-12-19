// Match Moonlight's XrDepthPad. Snap in hundredths to avoid floating-point
// drift, including at the negative end of the placement axis.
const clamp = value => Math.max(0, Math.min(1, value))
function snap(fraction, min, max, step) {
  const steps = Math.round(((max - min) * 100) / step)
  return (Math.round(min * 100) + Math.round(clamp(fraction) * steps) * step) / 100
}
export function depthPadPosition(x, y, limits) {
  return {
    strength: snap(x, limits.strength_min, limits.strength_max, 5),
    zero_adjustment: snap(1 - y, limits.zero_adjustment_min, limits.zero_adjustment_max, 1),
  }
}
export function depthPadPoint({ strength, zero_adjustment }, limits) {
  return {
    x: clamp((strength - limits.strength_min) / (limits.strength_max - limits.strength_min)),
    y: clamp(
      (limits.zero_adjustment_max - zero_adjustment) / (limits.zero_adjustment_max - limits.zero_adjustment_min),
    ),
  }
}
