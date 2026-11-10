<script setup>
import { onMounted, ref, watch } from 'vue'
import { loggedIn } from './api/http.js'
import { wsConnect, wsClose } from './api/ws.js'
import { loadAll } from './composables/useBoard.js'
import LoginView from './components/LoginView.vue'
import AppHeader from './components/AppHeader.vue'
import PortTable from './components/PortTable.vue'
import PortForm from './components/PortForm.vue'
import NetForm from './components/NetForm.vue'
import TrafficChart from './components/TrafficChart.vue'
import PortMonitor from './components/PortMonitor.vue'

const ready = ref(false)
const error = ref('')
const sel = ref(1) // выбранный порт, нумерация с 1

async function start() {
  error.value = ''
  try {
    await loadAll()
    ready.value = true
    wsConnect()
  } catch (e) {
    if (e.status !== 401) error.value = e.message
  }
}

watch(loggedIn, (v) => {
  if (v) start()
  else { ready.value = false; wsClose() }
})
onMounted(() => { if (loggedIn.value) start() })
</script>

<template>
  <LoginView v-if="!loggedIn" @done="loggedIn = true" />
  <template v-else>
    <AppHeader />
    <main class="p-4 flex flex-col gap-4">
      <div v-if="error" role="alert" class="alert alert-error">
        <span>Плата не отвечает: {{ error }}</span>
        <button class="btn btn-sm" @click="start">Повторить</button>
      </div>
      <div v-else-if="!ready" class="flex items-center gap-2 opacity-70"><span class="loading loading-spinner"></span>Загрузка…</div>
      <template v-else>
        <PortTable v-model="sel" />
        <div class="grid gap-4 lg:grid-cols-2">
          <PortForm :n="sel" />
          <NetForm />
        </div>
        <TrafficChart />
        <PortMonitor v-model="sel" />
      </template>
    </main>
  </template>
</template>
