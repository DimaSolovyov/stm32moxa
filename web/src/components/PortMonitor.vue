<script setup>
import { nextTick, onUnmounted, ref, watch } from 'vue'
import { board } from '../composables/useBoard.js'
import { onMonitor, wsSend, wsUp, toB64 } from '../api/ws.js'
import { toHex, toVis, parseSendInput } from '../format.js'

// Монитор: подписка на порт через /ws, лог в <pre>. Не xterm.js — это лог, не терминал.
const sel = defineModel({ type: Number })
const MAX_LINES = 500
const lines = ref([]) // { id, ts, dir, text }
const input = ref('')
const EOLS = [['\r\n', 'CR+LF'], ['\n', 'LF'], ['\r', 'CR'], ['', 'нет']]
const eol = ref('\r\n')
const hexView = ref(false)
const paused = ref(false)
const term = ref(null)
let id = 0

const ts = () => {
  const d = new Date()
  return d.toTimeString().slice(0, 8) + '.' + String(d.getMilliseconds()).padStart(3, '0')
}

function push(dir, bytes) {
  if (paused.value) return
  lines.value.push({ id: id++, ts: ts(), dir, bytes })
  if (lines.value.length > MAX_LINES) lines.value.splice(0, lines.value.length - MAX_LINES)
  nextTick(() => { if (term.value) term.value.scrollTop = term.value.scrollHeight })
}

onMonitor((f) => { if (f.n === sel.value) push(f.dir, f.data) })

function subscribe() {
  lines.value = []
  wsSend({ t: 'mon', n: sel.value })
}
watch([sel, wsUp], () => { if (wsUp.value) subscribe() }, { immediate: true })
onUnmounted(() => wsSend({ t: 'mon', n: 0 }))

function send() {
  if (!input.value) return
  wsSend({ t: 'send', n: sel.value, b64: toB64(parseSendInput(input.value, eol.value)) })
  input.value = ''
}
</script>

<template>
  <section id="mon" class="card bg-base-100 shadow-sm">
    <div class="card-body p-4 gap-3">
      <h2 class="card-title text-sm uppercase tracking-wide opacity-70">
        Монитор порта
        <select v-model.number="sel" class="select select-xs w-auto ml-auto normal-case">
          <option v-for="p in board.ports" :key="p.n" :value="p.n">{{ p.n }} · {{ p.uart.toUpperCase() }}</option>
        </select>
      </h2>
      <pre ref="term" class="bg-neutral text-neutral-content rounded-box p-3 h-60 overflow-y-auto whitespace-pre-wrap break-all text-xs font-mono"><template v-for="l in lines" :key="l.id"><span class="opacity-50">{{ l.ts }}</span> <span :class="l.dir ? 'text-tx' : 'text-rx'">{{ l.dir ? 'TX →' : 'RX ←' }}</span> {{ hexView ? toHex(l.bytes) : toVis(l.bytes) }}
</template></pre>
      <div class="flex flex-wrap items-center gap-2">
        <input v-model="input" type="text" class="input input-sm flex-1 min-w-48 font-mono" placeholder="Отправить в порт… (\r \n \x1B)" @keydown.enter="send">
        <select v-model="eol" class="select select-sm w-auto"><option v-for="[v, t] in EOLS" :key="t" :value="v">{{ t }}</option></select>
        <label class="flex items-center gap-1 text-sm cursor-pointer"><input v-model="hexView" type="checkbox" class="toggle toggle-sm"> HEX</label>
        <label class="flex items-center gap-1 text-sm cursor-pointer"><input v-model="paused" type="checkbox" class="toggle toggle-sm"> Пауза</label>
        <button class="btn btn-sm btn-ghost" type="button" @click="lines = []">Очистить</button>
        <div class="tooltip tooltip-left" data-tip="Байты смешиваются с потоком TCP-клиента">
          <button type="button" class="btn btn-sm btn-primary" :disabled="!wsUp" @click="send">Отправить</button>
        </div>
      </div>
    </div>
  </section>
</template>
