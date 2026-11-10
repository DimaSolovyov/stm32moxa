// Общее состояние платы: info, порты, сеть, сервисы, история трафика.
// Один модуль вместо Pinia: reactive-объекты, общие для всех компонентов.
import { reactive, ref } from 'vue'
import { get, put, post } from '../api/http.js'
import { onStats } from '../api/ws.js'
import { delta32 } from '../format.js'

export const HIST = 60 // секунд на графике

export const board = reactive({
  info: null,
  ports: [],
  net: null,
  uptime: 0,
})

// rates[i] = [rx Б/с, tx Б/с]; hist[i] = { rx: [...60], tx: [...60] }
export const rates = ref([])
export const hist = ref([])
let prev = null

export async function loadAll() {
  const [info, ports, net] = await Promise.all([
    get('/api/info'), get('/api/ports'), get('/api/net'),
  ])
  Object.assign(board, { info, ports, net, uptime: info.uptime_s })
  if (hist.value.length !== ports.length) {
    hist.value = ports.map(() => ({ rx: Array(HIST).fill(0), tx: Array(HIST).fill(0) }))
    rates.value = ports.map(() => [0, 0])
    prev = null
  }
}

const MODES = [null, 'raw', 'rfc']

// Обработка кадра stats из /ws (экспортируется для тестов)
export function handleStats(m) {
  board.uptime = m.up
  let anyClient = false
  m.p.forEach(([rx, tx, cl, errs], i) => {
    const p = board.ports[i]
    if (!p) return
    if (prev?.[i]) {
      const r = [delta32(rx, prev[i][0]), delta32(tx, prev[i][1])]
      rates.value[i] = r
      const h = hist.value[i]
      h.rx.push(r[0]); h.rx.shift()
      h.tx.push(r[1]); h.tx.shift()
    }
    p.stats.rx = rx
    p.stats.tx = tx
    p.errors = errs
    const mode = MODES[cl]
    if ((p.client?.mode ?? null) !== mode) {
      p.client = mode ? { mode } : null
      if (mode) refreshPorts() // адрес нового клиента есть только в /api/ports
    }
    if (mode) anyClient = true
  })
  // RFC2217-клиент может менять скорость/формат: пока есть клиент —
  // перечитываем порты каждый тик (client/cfg/active)
  if (anyClient) refreshPorts()
  prev = m.p.map((x) => [x[0], x[1]])
}
onStats(handleStats)

let refreshing = false
// Перечитать список портов: адрес клиента, cfg (сохранённое),
// active (фактическое, если RFC2217-клиент его изменил)
async function refreshPorts() {
  if (refreshing) return
  refreshing = true
  try {
    const ports = await get('/api/ports')
    ports.forEach((p, i) => {
      const cur = board.ports[i]
      if (cur) Object.assign(cur, { client: p.client, cfg: p.cfg, active: p.active ?? null })
    })
  } catch { /* следующий stats повторит */ } finally { refreshing = false }
}

export async function savePort(n, cfg) {
  const p = await put(`/api/ports/${n}`, cfg)
  Object.assign(board.ports[n - 1], p)
}

export async function kickClient(n) {
  await post(`/api/ports/${n}/kick`)
  board.ports[n - 1].client = null
}

export async function resetStats(n) {
  await post(`/api/ports/${n}/reset-stats`)
  prev = null
}

export async function saveNet(cfg) {
  board.net = await put('/api/net', cfg)
}

// Перечитать сеть и info (фактический адрес, например после получения адреса по DHCP)
export async function refreshNet() {
  const [net, info] = await Promise.all([get('/api/net'), get('/api/info')])
  board.net = net
  board.info = info
}
