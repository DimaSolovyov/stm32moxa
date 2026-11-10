// WebSocket /ws: счётчики раз в секунду (текст JSON) и монитор порта (бинарные кадры).
//   сервер -> {"t":"stats","up":123,"p":[[rx,tx,client,err],...]}   client: 0 нет, 1 raw, 2 rfc
//   клиент -> {"t":"mon","n":3} / {"t":"mon","n":0} / {"t":"send","n":3,"b64":"..."}
//   сервер -> [u8 n][u8 dir 0=RX 1=TX][u32 ms LE][данные...]
import { ref } from 'vue'
import { MOCK } from './http.js'
import { MockSocket } from './mock.js'

export const wsUp = ref(false)
let sock = null
let retry = null
const handlers = { stats: () => {}, mon: () => {} }

export function onStats(fn) { handlers.stats = fn }
export function onMonitor(fn) { handlers.mon = fn }

export function wsConnect() {
  clearTimeout(retry)
  const url = `${location.protocol === 'https:' ? 'wss' : 'ws'}://${location.host}/ws`
  sock = MOCK ? new MockSocket() : new WebSocket(url)
  sock.binaryType = 'arraybuffer'
  sock.onopen = () => { wsUp.value = true }
  sock.onclose = () => {
    wsUp.value = false
    if (sock) retry = setTimeout(wsConnect, 2000)
  }
  sock.onmessage = (ev) => {
    if (typeof ev.data === 'string') {
      const m = JSON.parse(ev.data)
      if (m.t === 'stats') handlers.stats(m)
      return
    }
    const dv = new DataView(ev.data)
    handlers.mon({
      n: dv.getUint8(0),
      dir: dv.getUint8(1),
      ms: dv.getUint32(2, true),
      data: new Uint8Array(ev.data, 6),
    })
  }
}

export function wsClose() {
  const s = sock
  sock = null
  clearTimeout(retry)
  s?.close()
}

export function wsSend(obj) {
  if (sock && wsUp.value) sock.send(JSON.stringify(obj))
}

export function toB64(bytes) {
  let s = ''
  for (const b of bytes) s += String.fromCharCode(b)
  return btoa(s)
}
