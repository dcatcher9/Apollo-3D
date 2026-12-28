// Sends a value that changes quickly, such as a slider's position: one request at a time, and
// after it the newest value that has not been sent yet. The values in between are skipped.
// Every call returns a promise that settles when nothing is left to send.
export function latestValueSender(send, intervalMs = 0) {
  let nextSendAt = 0
  let wanted
  let unsent = false
  let running = null
  return value => {
    wanted = value
    unsent = true
    running ??= (async () => {
      try {
        while (unsent) {
          // Read wanted after the wait. A move during the request or the cooldown replaces
          // the pending value, so the last one of a gesture is always sent.
          if (intervalMs > 0) {
            const wait = nextSendAt - performance.now()
            if (wait > 0) await new Promise(resolve => setTimeout(resolve, Math.ceil(wait)))
            nextSendAt = performance.now() + intervalMs
          }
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
