<script setup>
import { ref } from 'vue'
import { post, MOCK } from '../api/http.js'

const emit = defineEmits(['done'])
const user = ref('admin')
const pass = ref(MOCK ? 'admin' : '')
const busy = ref(false)
const error = ref('')

async function submit() {
  busy.value = true
  error.value = ''
  try {
    await post('/api/login', { user: user.value, pass: pass.value })
    emit('done')
  } catch (e) {
    error.value = e.status === 401 ? 'Неверный логин или пароль' : e.message
  } finally {
    busy.value = false
  }
}
</script>

<template>
  <div class="min-h-screen flex items-center justify-center p-4">
    <form class="card bg-base-100 shadow w-full max-w-sm" @submit.prevent="submit">
      <div class="card-body gap-3">
        <h2 class="card-title"><span class="status status-success"></span>stm32_moxa</h2>
        <label class="floating-label">
          <span>Пользователь</span>
          <input v-model="user" class="input w-full" placeholder="Пользователь" autocomplete="username" required>
        </label>
        <label class="floating-label">
          <span>Пароль</span>
          <input v-model="pass" type="password" class="input w-full" :class="{ 'input-error': error }" placeholder="Пароль" autocomplete="current-password" required>
        </label>
        <p v-if="error" class="text-error text-sm">{{ error }}</p>
        <button type="submit" class="btn btn-primary" :disabled="busy">
          <span v-if="busy" class="loading loading-spinner loading-sm"></span>Войти
        </button>
        <p class="text-xs opacity-60">Соединение без TLS: используйте только в доверенной сети.</p>
      </div>
    </form>
  </div>
</template>
