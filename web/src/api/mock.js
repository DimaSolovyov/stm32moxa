// Фиктивная плата для `npm run dev:mock`. В обычную сборку не попадает
// (вызовы стоят под import.meta.env.MODE === 'mock' и вырезаются).
// Порядок как в прошивке (boards/nucleo_f767zi.overlay); порт 5 — UART8 на прерываниях
const UARTS = ['usart2', 'usart6', 'uart7', 'uart5', 'uart8', 'usart1', 'uart4']
const BASE = [[1800, 200], [60, 55], [0, 0], [5200, 90], [12, 4], [38000, 7400], [0, 0]]
const SAMPLES = ['$GPGGA,184455.00,5545.1234,N,03737.5678,E,1,08,0.9,152.3,M,,M,,*5C',
  'T=23.41C H=41.2% P=1012.6hPa\r\n', 'OK\r\n', 'relay1=ON relay2=OFF\r\n', '\x02\x10\x03\x00\x0A\xC5\xCD']

let state = null
function st() {
  if (state) return state
  state = {
    t0: Date.now() - (2 * 86400 + 4 * 3600) * 1000,
    logged: false,
    net: { mode: 'static', ip: '192.168.31.200', prefix: 24, gw: '192.168.31.1', dns: '192.168.31.1', hostname: 'moxa', web_port: 80 },
    ports: UARTS.map((uart, i) => ({
      n: i + 1, uart, dma: uart !== 'uart8',
      cfg: [
        { baud: 115200, bits: 8, parity: 'N', stop: '1' }, { baud: 9600, bits: 8, parity: 'N', stop: '1' },
        { baud: 115200, bits: 8, parity: 'N', stop: '1' }, { baud: 57600, bits: 8, parity: 'E', stop: '1' },
        { baud: 19200, bits: 7, parity: 'E', stop: '1' }, { baud: 460800, bits: 8, parity: 'N', stop: '1' },
        { baud: 38400, bits: 8, parity: 'N', stop: '2' }][i],
      // Порт 2: RFC2217-клиент снес скорость на лету (active ≠ cfg)
      active: i === 1 ? { baud: 4800, bits: 8, parity: 'N', stop: '1' } : null,
      raw_port: 4001 + i, rfc_port: 5001 + i,
      client: [1, 2, 0, 1, 0, 1, 0][i],
      stats: { rx: 0, tx: 0, rx_dropped: 0, overrun: 0, parity: 0, framing: i === 4 ? 3 : 0, breaks: 0 },
    })),
  }
  return state
}

// Фактический адрес интерфейса. В DHCP первые 2 с адреса ещё нет (state: 'requesting').
function netCurrent(s) {
  const n = s.net
  if (n.mode === 'static') return { source: 'static', state: 'bound', ip: n.ip, prefix: n.prefix, gw: n.gw, dns: n.dns }
  if (Date.now() - (s.dhcpAt || 0) < 2000) return { source: 'dhcp', state: 'requesting', ip: '', prefix: 0, gw: '', dns: '' }
  const lease = 86400 - Math.floor((Date.now() - s.dhcpAt) / 1000)
  return { source: 'dhcp', state: 'bound', ip: '192.168.31.57', prefix: 24, gw: '192.168.31.1', dns: '192.168.31.1', lease_s: lease, server: '192.168.31.1' }
}

const clientObj = (p) => p.client ? { ip: `192.168.31.${40 + p.n}`, port: 50000 + p.n, mode: p.client === 1 ? 'raw' : 'rfc' } : null
const portOut = (p) => ({ ...p, client: clientObj(p) })
const err = (status, message) => Object.assign(new Error(message), { status })
const sleep = (ms) => new Promise((r) => setTimeout(r, ms))

export async function handle(method, path, body) {
  // Как настоящий fetch: каждый ответ — новый объект, без общих ссылок с состоянием mock.
  const res = await route(method, path, body)
  return res === undefined || res === null ? null : JSON.parse(JSON.stringify(res))
}

async function route(method, path, body) {
  const s = st()
  await sleep(150)
  if (path === '/api/login' && method === 'POST') {
    if (body.user !== 'admin' || body.pass !== 'admin') throw err(401, 'Неверный логин или пароль (в mock: admin/admin)')
    s.logged = true
    return null
  }
  if (!s.logged) {
    const { loggedIn } = await import('./http.js')
    loggedIn.value = false
    throw err(401, 'Требуется вход')
  }
  let m
  if (path === '/api/logout') { s.logged = false; return null }
  if (path === '/api/info') return {
    fw: '0.4.0-mock', build: 'mock', mac: '00:80:E1:3A:12:7F', ip: netCurrent(s).ip || s.net.ip,
    uptime_s: Math.floor((Date.now() - s.t0) / 1000), link: { up: true, speed: 100, duplex: 'full' },
    ram: { used: 151000, total: 393216 }, cpu_pct: 14,
  }
  if (path === '/api/ports') return s.ports.map(portOut)
  if ((m = path.match(/^\/api\/ports\/(\d+)(\/.*)?$/))) {
    const p = s.ports[+m[1] - 1]
    if (!p) throw err(404, 'Нет такого порта')
    if (method === 'PUT') { Object.assign(p.cfg, body); p.active = null; return portOut(p) }
    if (m[2] === '/kick') { p.client = 0; p.active = null; return null }
    if (m[2] === '/reset-stats') { for (const k in p.stats) p.stats[k] = 0; return null }
  }
  if (path === '/api/net') {
    if (method === 'PUT') {
      const { current, ...cfg } = body
      Object.assign(s.net, cfg)
      s.dhcpAt = Date.now()
    }
    return { ...s.net, current: netCurrent(s) }
  }
  if (path.startsWith('/api/system/') || path === '/api/password') return null
  throw err(404, 'Нет такого пути: ' + path)
}

export class MockSocket {
  constructor() {
    this.mon = 0
    setTimeout(() => {
      this.onopen?.()
      this.timer = setInterval(() => this.tick(), 1000)
      this.tick()
    }, 100)
  }
  tick() {
    const s = st()
    s.ports.forEach((p, i) => {
      const [a, b] = BASE[i]
      p.stats.rx = (p.stats.rx + Math.round(a * (0.6 + Math.random() * 0.8) * (Math.random() < 0.08 ? 2.2 : 1))) >>> 0
      p.stats.tx = (p.stats.tx + Math.round(b * (0.5 + Math.random()))) >>> 0
    })
    const msg = {
      t: 'stats', up: Math.floor((Date.now() - s.t0) / 1000),
      p: s.ports.map((p) => [p.stats.rx, p.stats.tx, p.client, p.stats.overrun + p.stats.parity + p.stats.framing]),
    }
    this.onmessage?.({ data: JSON.stringify(msg) })
    if (this.mon && Math.random() < 0.7) this.frame(this.mon, 0, SAMPLES[Math.floor(Math.random() * SAMPLES.length)])
  }
  frame(n, dir, str) {
    const bytes = Uint8Array.from(str, (c) => c.charCodeAt(0))
    const buf = new ArrayBuffer(6 + bytes.length)
    const dv = new DataView(buf)
    dv.setUint8(0, n); dv.setUint8(1, dir); dv.setUint32(2, Date.now() % 0x100000000, true)
    new Uint8Array(buf, 6).set(bytes)
    this.onmessage?.({ data: buf })
  }
  send(text) {
    const m = JSON.parse(text)
    if (m.t === 'mon') this.mon = m.n
    if (m.t === 'send') {
      this.frame(m.n, 1, atob(m.b64))
      setTimeout(() => this.frame(m.n, 0, 'OK\r\n'), 150)
    }
  }
  close() { clearInterval(this.timer); this.onclose?.() }
}
