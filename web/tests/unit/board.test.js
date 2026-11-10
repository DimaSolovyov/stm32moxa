// Общее состояние: загрузка, обработка stats из /ws (скорости, переполнение счётчиков).
import { beforeAll, describe, expect, it } from 'vitest'
import { post } from '../../src/api/http.js'
import { board, handleStats, hist, loadAll, rates, savePort } from '../../src/composables/useBoard.js'

const frame = (up, p) => ({ t: 'stats', up, p })

describe('useBoard', () => {
  beforeAll(async () => {
    await post('/api/login', { user: 'admin', pass: 'admin' })
    await loadAll()
  })

  it('loadAll заполняет info, порты, сеть, сервисы', () => {
    expect(board.info.mac).toBe('00:80:E1:3A:12:7F')
    expect(board.ports).toHaveLength(7)
    expect(board.net.ip).toBe('192.168.31.200')
    expect(hist.value).toHaveLength(7)
  })

  it('stats: скорость = разница счётчиков, с учётом переполнения', () => {
    const base = board.ports.map(() => [0, 0, 0, 0])
    base[0] = [0xffffff00, 100, 1, 0]
    handleStats(frame(10, base))
    const next = base.map((x) => [...x])
    next[0] = [0x00000100, 160, 1, 2] // переполнение rx: +512
    handleStats(frame(11, next))
    expect(rates.value[0]).toEqual([512, 60])
    expect(hist.value[0].rx.at(-1)).toBe(512)
    expect(board.ports[0].stats.rx).toBe(0x100)
    expect(board.ports[0].errors).toBe(2)
    expect(board.uptime).toBe(11)
  })

  it('stats: клиент пропал и появился', () => {
    const p = board.ports.map(() => [0, 0, 0, 0])
    handleStats(frame(12, p))
    expect(board.ports[1].client).toBeNull()
    p[1] = [0, 0, 2, 0]
    handleStats(frame(13, p))
    expect(board.ports[1].client.mode).toBe('rfc')
  })

  it('savePort обновляет порт в таблице (регрессия: чётность/стоп-биты)', async () => {
    await savePort(7, { baud: 38400, bits: 8, parity: 'E', stop: '1.5' })
    expect(board.ports[6].cfg).toEqual({ baud: 38400, bits: 8, parity: 'E', stop: '1.5' })
  })
})
