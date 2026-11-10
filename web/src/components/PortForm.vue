<script setup>
import { computed, reactive, ref, watch } from 'vue'
import { board, savePort, kickClient, resetStats } from '../composables/useBoard.js'
import { fmtLine } from '../format.js'

const props = defineProps({ n: { type: Number, required: true } })
const BAUDS = [1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600]

const port = computed(() => board.ports[props.n - 1])
const f = reactive({ baud: 115200, bits: 8, parity: 'N', stop: '1' })
const busy = ref(false)
const msg = ref('')

function reset() {
  Object.assign(f, port.value.cfg)
  msg.value = ''
}
watch(() => props.n, reset, { immediate: true })

async function apply() {
  busy.value = true
  msg.value = ''
  try {
    await savePort(props.n, { ...f })
    msg.value = 'Сохранено'
  } catch (e) {
    msg.value = 'Ошибка: ' + e.message
  } finally {
    busy.value = false
  }
}

const clientText = computed(() => {
  const c = port.value.client
  if (!c) return 'нет клиента'
  const tcp = c.mode === 'raw' ? `raw TCP ${port.value.raw_port}` : `RFC2217 ${port.value.rfc_port}`
  return c.ip ? `${c.ip} (${tcp})` : tcp
})
</script>

<template>
  <section class="card bg-base-100 shadow-sm">
    <form class="card-body p-4 gap-3" @submit.prevent="apply">
      <h2 class="card-title text-sm uppercase tracking-wide opacity-70">
        Настройки порта <span class="ml-auto text-xs normal-case font-normal">порт {{ port.n }} · {{ port.uart.toUpperCase() }}</span>
      </h2>
      <div class="grid grid-cols-2 gap-3">
        <label class="flex flex-col gap-1 text-xs opacity-80">Скорость, бод
          <select v-model.number="f.baud" class="select select-sm w-full"><option v-for="b in BAUDS" :key="b" :value="b">{{ b }}</option></select>
        </label>
        <label class="flex flex-col gap-1 text-xs opacity-80">Биты данных
          <select v-model.number="f.bits" class="select select-sm w-full"><option :value="7">7</option><option :value="8">8</option></select>
        </label>
        <label class="flex flex-col gap-1 text-xs opacity-80">Чётность
          <select v-model="f.parity" class="select select-sm w-full"><option value="N">None</option><option value="E">Even</option><option value="O">Odd</option></select>
        </label>
        <label class="flex flex-col gap-1 text-xs opacity-80">Стоп-биты
          <select v-model="f.stop" class="select select-sm w-full"><option>1</option><option>1.5</option><option>2</option></select>
        </label>
      </div>
      <div v-if="port.active" class="alert alert-warning text-xs py-1.5">
        Сейчас работает: {{ port.active.baud }} {{ fmtLine(port.active) }} — параметры изменены RFC2217-клиентом
      </div>
      <div class="flex flex-col gap-1 text-xs opacity-80">Клиент
        <div class="join w-full">
          <input :value="clientText" readonly class="input input-sm join-item flex-1 font-mono">
          <button type="button" class="btn btn-sm join-item" :disabled="!port.client" @click="kickClient(port.n)">Отключить</button>
          <button type="button" class="btn btn-sm join-item" @click="resetStats(port.n)">Сбросить счётчики</button>
        </div>
      </div>
      <div class="card-actions items-center mt-auto">
        <span class="text-xs opacity-60 mr-auto">{{ msg || 'Сохраняется во flash, порт перезапускается без перезагрузки платы' }}</span>
        <button type="button" class="btn btn-sm btn-ghost" @click="reset">Отмена</button>
        <button type="submit" class="btn btn-sm btn-primary" :disabled="busy">
          <span v-if="busy" class="loading loading-spinner loading-xs"></span>Применить
        </button>
      </div>
    </form>
  </section>
</template>
