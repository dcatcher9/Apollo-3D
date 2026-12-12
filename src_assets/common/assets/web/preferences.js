// A denied storage getter or quota error must not block sign-in or theme changes.
export function readPreference(key) {
  try {
    return localStorage.getItem(key)
  } catch {
    return null
  }
}

export function writePreference(key, value) {
  try {
    if (value === null) localStorage.removeItem(key)
    else localStorage.setItem(key, value)
  } catch {
    // Browser preferences are optional.
  }
}

export function loadLoginUsername() {
  const saved = readPreference('login_username')
  const legacy = readPreference('login')
  if (legacy === null) return saved

  // Old versions could store plaintext credentials. Drop them even for malformed
  // data, a newer username or a failed migration. Never log the original value.
  writePreference('login', null)
  if (saved !== null) return saved
  try {
    const username = JSON.parse(legacy)?.username
    if (typeof username === 'string' && username) {
      writePreference('login_username', username)
      return username
    }
  } catch {
    // Ignore corrupt data.
  }
  return null
}
