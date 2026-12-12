import { readPreference } from './preferences.js'

export function getPreferredTheme() {
  const theme = readPreference('theme')
  return theme === 'light' || theme === 'dark' ? theme : 'auto'
}

export function systemThemeQuery() {
  return window.matchMedia('(prefers-color-scheme: dark)')
}

export function applyTheme(theme, media) {
  const resolved = theme === 'auto' ? (media.matches ? 'dark' : 'light') : theme
  document.documentElement.setAttribute('data-bs-theme', resolved)
}

export function loadAutoTheme() {
  const media = systemThemeQuery()
  const update = () => applyTheme(getPreferredTheme(), media)
  update()
  media.addEventListener('change', update)
}
