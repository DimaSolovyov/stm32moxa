export const fmtInt = (n) => n.toLocaleString('ru-RU')

// 1234 -> "1.2 К", для скоростей и шкалы графика
export const fmtShort = (n) =>
  n >= 1e6 ? (n / 1e6).toFixed(2) + ' М' : n >= 1e3 ? (n / 1e3).toFixed(1) + ' К' : String(Math.round(n))

export const fmtUptime = (s) => {
  const d = Math.floor(s / 86400)
  const h = s % 86400
  const p = (x) => String(x).padStart(2, '0')
  return `${d}d ${p(Math.floor(h / 3600))}:${p(Math.floor((h % 3600) / 60))}:${p(h % 60)}`
}

export const fmtLine = (c) => `${c.bits}${c.parity}${c.stop}`

// Разница накопительных uint32 с учётом переполнения
export const delta32 = (now, prev) => (now - prev + 0x100000000) % 0x100000000

export const MODE = ['', 'raw', 'rfc']

// Монитор: байты -> HEX "0D 0A"
export const toHex = (b) => Array.from(b, (x) => x.toString(16).padStart(2, '0').toUpperCase()).join(' ')

// Монитор: байты -> видимый текст; CR скрываем, LF -> ↵, прочие непечатные -> ·
export const toVis = (b) =>
  Array.from(b, (x) => (x === 13 ? '' : x === 10 ? '↵' : x >= 32 && x < 127 ? String.fromCharCode(x) : '·')).join('')

// Строка ввода монитора -> байты: \r, \n, \xNN раскрываются, в конце добавляется eol
export function parseSendInput(s, eol = '') {
  const t = s
    .replace(/\\r/g, '\r')
    .replace(/\\n/g, '\n')
    .replace(/\\x([0-9a-f]{2})/gi, (_, h) => String.fromCharCode(parseInt(h, 16)))
  return Uint8Array.from(t + eol, (c) => c.charCodeAt(0) & 0xff)
}
