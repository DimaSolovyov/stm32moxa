<script setup>
import { computed, onUnmounted, reactive, ref } from 'vue'
import { board, refreshNet, saveNet } from '../composables/useBoard.js'
import { post } from '../api/http.js'

const { current: _cur, ...initial } = board.net
const f = reactive(initial)
const busy = ref(false)
const msg = ref('')

const IP_RE = /^(25[0-5]|2[0-4]\d|1?\d?\d)(\.(25[0-5]|2[0-4]\d|1?\d?\d)){3}$/
const bad = (v) => f.mode === 'static' && !IP_RE.test(v || '')

async function apply() {
  if (f.mode === 'static' && [f.ip, f.gw].some((v) => !IP_RE.test(v || ''))) {
    msg.value = 'Проверьте адреса'
    return
  }
  busy.value = true
  msg.value = ''
  try {
    const { web_port, ...cfg } = f
    await saveNet(cfg)
    if (f.mode === 'dhcp') startPoll()
    else await refreshNet()
    msg.value = f.mode === 'static'
      ? `Плата переходит на ${f.ip}`
      : 'Плата запрашивает адрес по DHCP. Если страница отвалится, новый адрес смотри в роутере или в UART-shell (net show)'
  } catch (e) {
    msg.value = 'Ошибка: ' + e.message
  } finally {
    busy.value = false
  }
}

// Что показывать в полях адреса: в режиме DHCP — фактически полученное платой
const cur = computed(() => board.net.current)
const dhcpActive = computed(() => f.mode === 'dhcp' && board.net.mode === 'dhcp')
const shown = computed(() => (dhcpActive.value ? cur.value : f))
const fmtLease = (s) => `${Math.floor(s / 3600)} ч ${Math.floor((s % 3600) / 60)} мин`

// Пока ждём адрес от DHCP, перечитываем сеть раз в 2 с
let poll = null
function startPoll() {
  clearInterval(poll)
  poll = setInterval(async () => {
    if (!dhcpActive.value || cur.value?.state === 'bound') { clearInterval(poll); return }
    try { await refreshNet() } catch { /* следующая попытка */ }
  }, 2000)
}
if (dhcpActive.value && cur.value?.state !== 'bound') startPoll()
onUnmounted(() => clearInterval(poll))

async function reboot() {
  msg.value = 'Перезагрузка…'
  await post('/api/system/reboot')
}
</script>

<template>
  <section id="net" class="card bg-base-100 shadow-sm">
    <form class="card-body p-4 gap-3" @submit.prevent="apply">
      <h2 class="card-title text-sm uppercase tracking-wide opacity-70">Сеть</h2>
      <div class="join w-full">
        <button type="button" class="btn btn-sm join-item flex-1" :class="{ 'btn-primary': f.mode === 'static' }" @click="f.mode = 'static'">Статический</button>
        <button type="button" class="btn btn-sm join-item flex-1" :class="{ 'btn-primary': f.mode === 'dhcp' }" @click="f.mode = 'dhcp'">DHCP</button>
      </div>
      <div v-if="f.mode === 'dhcp'" class="text-xs rounded-box border border-base-300 px-3 py-2 flex flex-wrap items-center gap-x-3 gap-y-1">
        <template v-if="!dhcpActive"><span class="opacity-70">Адрес будет получен по DHCP после «Применить»</span></template>
        <template v-else-if="cur?.state !== 'bound'"><span class="loading loading-dots loading-xs"></span><span>Ожидание адреса от DHCP-сервера…</span></template>
        <template v-else>
          <span class="badge badge-sm badge-success badge-outline">DHCP</span>
          <span>Получен адрес <b class="font-mono" data-test="dhcp-ip">{{ cur.ip }}/{{ cur.prefix }}</b></span>
          <span v-if="cur.server" class="opacity-70">сервер {{ cur.server }}</span>
          <span v-if="cur.lease_s" class="opacity-70">аренда ещё {{ fmtLease(cur.lease_s) }}</span>
        </template>
      </div>
      <div class="grid grid-cols-2 gap-3">
        <label class="flex flex-col gap-1 text-xs opacity-80">IP-адрес
          <input v-if="f.mode === 'static'" v-model.trim="f.ip" class="input input-sm w-full font-mono" :class="{ 'input-error': bad(f.ip) }">
          <input v-else :value="shown.ip || '—'" class="input input-sm w-full font-mono" disabled>
        </label>
        <label class="flex flex-col gap-1 text-xs opacity-80">Префикс
          <input v-if="f.mode === 'static'" v-model.number="f.prefix" type="number" min="1" max="32" class="input input-sm w-full font-mono">
          <input v-else :value="shown.prefix || '—'" class="input input-sm w-full font-mono" disabled>
        </label>
        <label class="flex flex-col gap-1 text-xs opacity-80">Шлюз
          <input v-if="f.mode === 'static'" v-model.trim="f.gw" class="input input-sm w-full font-mono" :class="{ 'input-error': bad(f.gw) }">
          <input v-else :value="shown.gw || '—'" class="input input-sm w-full font-mono" disabled>
        </label>
        <label class="flex flex-col gap-1 text-xs opacity-80">DNS
          <input v-if="f.mode === 'static'" v-model.trim="f.dns" class="input input-sm w-full font-mono">
          <input v-else :value="shown.dns || '—'" class="input input-sm w-full font-mono" disabled>
        </label>
        <label class="flex flex-col gap-1 text-xs opacity-80">Имя хоста
          <input v-model.trim="f.hostname" class="input input-sm w-full">
        </label>
        <label class="flex flex-col gap-1 text-xs opacity-80">Веб-порт (Kconfig)
          <input :value="f.web_port" readonly class="input input-sm w-full font-mono">
        </label>
      </div>
      <div class="card-actions items-center mt-auto">
        <span class="text-xs opacity-60 mr-auto">{{ msg || 'После применения плата перейдёт на новый адрес' }}</span>
        <button type="button" class="btn btn-sm btn-ghost" @click="reboot">Перезагрузить</button>
        <button type="submit" class="btn btn-sm btn-primary" :disabled="busy">
          <span v-if="busy" class="loading loading-spinner loading-xs"></span>Применить
        </button>
      </div>
    </form>
  </section>
</template>
