// Keep invalid preparation lists intact when saving unrelated options.
export function preparationCommands(value) {
  if (value == null || value === '') return []
  let rows = value
  if (typeof value === 'string') {
    try {
      rows = JSON.parse(value)
    } catch {
      return value
    }
  }
  if (
    !Array.isArray(rows) ||
    rows.some(
      (row) =>
        !row ||
        typeof row !== 'object' ||
        Array.isArray(row) ||
        typeof (row.do ?? '') !== 'string' ||
        typeof (row.undo ?? '') !== 'string',
    )
  ) {
    return typeof value === 'string' ? value : JSON.stringify(value)
  }
  // Match the host's JSON boolean reader. Nonempty strings like "false" must stay off.
  return rows.map((row) => ({
    ...row,
    elevated: [true, 1, '1', 'true'].includes(row.elevated),
  }))
}

export function validPacketSize(value) {
  if (typeof value !== 'number' && typeof value !== 'string') return false
  const size = Number(value)
  return (
    Number.isInteger(size) && (size === 0 || (size >= 200 && size <= 65459))
  )
}
