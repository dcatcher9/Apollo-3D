// Sends a value that changes quickly, such as a slider's position: one request at a time, and
// after it the newest value that has not been sent yet. The values in between are skipped.
// Every call returns a promise that settles when nothing is left to send.
export function latestValueSender(send) {
  let wanted
  let unsent = false
  let running = null
  return (value) => {
    wanted = value
    unsent = true
    running ??= (async () => {
      try {
        while (unsent) {
          unsent = false
          try {
            await send(wanted)
          } catch (error) {
            // Only the newest position decides the outcome of this drag.
            if (!unsent) throw error
          }
        }
      } finally {
        running = null
      }
    })()
    return running
  }
}
