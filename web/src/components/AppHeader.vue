<script setup>
import { board } from '../composables/useBoard.js'
import { wsUp } from '../api/ws.js'
import { post, loggedIn } from '../api/http.js'
import { theme, toggleTheme } from '../composables/useTheme.js'
import { fmtUptime } from '../format.js'

async function logout() {
  try { await post('/api/logout') } finally { loggedIn.value = false }
}
</script>

<template>
  <header class="navbar bg-base-100 border-b border-base-300 sticky top-0 z-10 min-h-12 px-4 gap-4">
    <div class="font-semibold flex items-center gap-2">
      <div class="tooltip tooltip-bottom" :data-tip="wsUp ? 'На связи' : 'Нет связи'">
        <span class="status" :class="wsUp ? 'status-success' : 'status-error'"></span>
      </div>
      stm32_moxa
    </div>
    <div v-if="board.info" class="hidden md:flex gap-4 text-xs opacity-70">
      <span>IP <b class="font-mono">{{ board.info.ip }}</b></span>
      <span>MAC <b class="font-mono">{{ board.info.mac }}</b></span>
      <span>Uptime <b class="font-mono">{{ fmtUptime(board.uptime) }}</b></span>
      <span>FW <b class="font-mono">{{ board.info.fw }}</b></span>
    </div>
    <nav class="ml-auto flex items-center gap-1">
      <a class="btn btn-ghost btn-sm hidden lg:inline-flex" href="#ports">Порты</a>
      <a class="btn btn-ghost btn-sm hidden lg:inline-flex" href="#net">Сеть</a>
      <a class="btn btn-ghost btn-sm hidden lg:inline-flex" href="#mon">Монитор</a>
      <label class="swap btn btn-ghost btn-sm btn-square" title="Тема">
        <input type="checkbox" :checked="theme === 'light'" @change="toggleTheme">
        <span class="swap-on">☀</span><span class="swap-off">☾</span>
      </label>
      <button class="btn btn-outline btn-sm" @click="logout">Выйти</button>
    </nav>
  </header>
</template>
