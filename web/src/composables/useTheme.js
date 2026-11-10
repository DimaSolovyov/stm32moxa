import { ref } from 'vue'

const KEY = 'moxa-theme'
const saved = (() => { try { return localStorage.getItem(KEY) } catch { return null } })()
const sys = window.matchMedia?.('(prefers-color-scheme: light)').matches ? 'light' : 'dark'
export const theme = ref(saved || sys)
document.documentElement.dataset.theme = theme.value

export function toggleTheme() {
  theme.value = theme.value === 'dark' ? 'light' : 'dark'
  document.documentElement.dataset.theme = theme.value
  try { localStorage.setItem(KEY, theme.value) } catch { /* без localStorage */ }
}
