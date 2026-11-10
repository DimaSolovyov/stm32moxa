// REST-клиент. Сессия в cookie sid (HttpOnly), её ставит POST /api/login.
// На 401 переводим приложение на экран входа.
import { ref } from 'vue'
import * as mock from './mock.js'

export const MOCK = import.meta.env.MODE === 'mock' || import.meta.env.VITE_MOCK === '1' // VITE_MOCK — для vitest
export const loggedIn = ref(MOCK ? false : true) // реальное состояние узнаём первым запросом

export class ApiError extends Error {
  constructor(status, message) {
    super(message)
    this.status = status
  }
}

export async function api(method, path, body) {
  if (MOCK) return mock.handle(method, path, body)
  const res = await fetch(path, {
    method,
    credentials: 'same-origin',
    headers: body !== undefined ? { 'Content-Type': 'application/json' } : undefined,
    body: body !== undefined ? JSON.stringify(body) : undefined,
  })
  if (res.status === 401) {
    loggedIn.value = false
    throw new ApiError(401, 'Требуется вход')
  }
  const text = await res.text()
  const data = text ? JSON.parse(text) : null
  if (!res.ok) throw new ApiError(res.status, data?.error || res.statusText)
  return data
}

export const get = (p) => api('GET', p)
export const put = (p, b) => api('PUT', p, b)
export const post = (p, b) => api('POST', p, b ?? {})
