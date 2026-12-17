// Keep the wire representation when a checkbox changes. The host accepts these
// full tokens case-insensitively (config::parse_bool).
const flags = new Map()
for (const [on, off] of [
  [true, false],
  [1, 0],
  ['1', '0'],
  ['true', 'false'],
  ['yes', 'no'],
  ['enabled', 'disabled'],
  ['enable', 'disable'],
  ['on', 'off'],
]) {
  flags.set(on, Object.freeze({ enabled: true, on, off }))
  flags.set(off, Object.freeze({ enabled: false, on, off }))
}

export function settingFlag(value) {
  return flags.get(
    typeof value === 'string' ? value.trim().toLowerCase() : value,
  )
}

export function settingEnabled(value, fallback = false) {
  if (value === undefined || value === null || value === '') return fallback
  return settingFlag(value)?.enabled ?? false
}
