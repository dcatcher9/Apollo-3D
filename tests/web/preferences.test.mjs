import test from 'node:test'
import assert from 'node:assert/strict'
import {
  loadLoginUsername,
  writePreference,
} from '../../src_assets/common/assets/web/preferences.js'
import {
  applyTheme,
  getPreferredTheme,
} from '../../src_assets/common/assets/web/theme.js'

function install(t, key, descriptor) {
  const previous = Object.getOwnPropertyDescriptor(globalThis, key)
  Object.defineProperty(globalThis, key, { ...descriptor, configurable: true })
  t.after(() => {
    if (previous) Object.defineProperty(globalThis, key, previous)
    else delete globalThis[key]
  })
}

function storage(t, data) {
  install(t, 'localStorage', {
    value: {
      getItem: (key) => data.get(key) ?? null,
      setItem: (key, value) => data.set(key, value),
      removeItem: (key) => data.delete(key),
    },
  })
}

test('denying access to storage does not prevent login or applying a theme', (t) => {
  install(t, 'localStorage', {
    get() {
      throw new Error('denied')
    },
  })
  assert.equal(loadLoginUsername(), null)
  writePreference('login_username', 'example')
  assert.equal(getPreferredTheme(), 'auto')
  let applied
  install(t, 'document', {
    value: {
      documentElement: {
        setAttribute: (key, value) => {
          applied = [key, value]
        },
      },
    },
  })
  applyTheme(getPreferredTheme(), { matches: true })
  assert.deepEqual(applied, ['data-bs-theme', 'dark'])
})

test('keep only the username and remove stale or corrupt legacy login records', (t) => {
  const data = new Map([
    ['login', JSON.stringify({ username: 'user', password: 'secret' })],
  ])
  storage(t, data)
  assert.equal(loadLoginUsername(), 'user')
  assert.deepEqual([...data], [['login_username', 'user']])
  data.set('login', '{"username":"stale"}')
  assert.equal(loadLoginUsername(), 'user')
  assert.equal(data.has('login'), false)
  writePreference('login_username', null)
  for (const invalid of ['', '{', 'null', '{"username":{}}']) {
    data.set('login', invalid)
    assert.equal(loadLoginUsername(), null)
    assert.equal(data.size, 0)
  }
})

test('even a failed preference write clears the old credentials', (t) => {
  const data = new Map([['login', '{"username":"name","password":"secret"}']])
  storage(t, data)
  localStorage.setItem = () => {
    throw new Error('quota')
  }
  assert.equal(loadLoginUsername(), 'name')
  assert.equal(data.size, 0)
})
