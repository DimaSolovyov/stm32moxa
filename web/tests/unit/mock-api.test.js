// Контракт API на примере mock: прошивка должна отвечать в том же формате (см. AGENTS.md, «API»).
import { beforeAll, describe, expect, it } from 'vitest'
import { handle } from '../../src/api/mock.js'

describe('mock API', () => {
  it('без входа отвечает 401', async () => {
    await expect(handle('GET', '/api/ports')).rejects.toMatchObject({ status: 401 })
  })

  it('неверный пароль — 401', async () => {
    await expect(handle('POST', '/api/login', { user: 'admin', pass: 'x' })).rejects.toMatchObject({ status: 401 })
  })

  describe('после входа', () => {
    beforeAll(() => handle('POST', '/api/login', { user: 'admin', pass: 'admin' }))

    it('/api/ports: 7 портов нужной формы', async () => {
      const ports = await handle('GET', '/api/ports')
      expect(ports).toHaveLength(7)
      for (const p of ports) {
        expect(p).toMatchObject({
          n: expect.any(Number), uart: expect.any(String), dma: expect.any(Boolean),
          raw_port: 4000 + p.n, rfc_port: 5000 + p.n,
          cfg: { baud: expect.any(Number), bits: expect.any(Number), parity: expect.stringMatching(/^[NEO]$/), stop: expect.stringMatching(/^(1|1\.5|2)$/) },
          stats: { rx: expect.any(Number), tx: expect.any(Number), overrun: 0, parity: 0 },
        })
        if (p.client) expect(p.client).toMatchObject({ ip: expect.any(String), mode: expect.stringMatching(/^(raw|rfc)$/) })
      }
      expect(ports[4]).toMatchObject({ uart: 'uart8', dma: false }) // порт 5 — UART8 на прерываниях
    })

    it('PUT /api/ports/n меняет чётность и стоп-биты', async () => {
      const p = await handle('PUT', '/api/ports/3', { baud: 9600, bits: 7, parity: 'O', stop: '2' })
      expect(p.cfg).toEqual({ baud: 9600, bits: 7, parity: 'O', stop: '2' })
      const again = (await handle('GET', '/api/ports'))[2]
      expect(again.cfg.parity).toBe('O')
      expect(again.cfg.stop).toBe('2')
    })

    it('ответ — новый объект, а не ссылка на состояние (регрессия: таблица не обновлялась)', async () => {
      const a = await handle('GET', '/api/ports')
      a[0].cfg.parity = 'X'
      const b = await handle('GET', '/api/ports')
      expect(b[0].cfg.parity).not.toBe('X')
    })

    it('kick убирает клиента', async () => {
      await handle('POST', '/api/ports/1/kick')
      expect((await handle('GET', '/api/ports'))[0].client).toBeNull()
    })

    it('DHCP: сначала requesting, потом bound с фактическим адресом', async () => {
      const r = await handle('PUT', '/api/net', { mode: 'dhcp' })
      expect(r.current).toMatchObject({ source: 'dhcp', state: 'requesting' })
      expect(r.ip).toBe('192.168.31.200') // статические настройки сохраняются на будущее
      await new Promise((ok) => setTimeout(ok, 2100))
      const n = await handle('GET', '/api/net')
      expect(n.current).toMatchObject({ source: 'dhcp', state: 'bound', ip: '192.168.31.57', prefix: 24, lease_s: expect.any(Number) })
      expect((await handle('GET', '/api/info')).ip).toBe('192.168.31.57')
      await handle('PUT', '/api/net', { mode: 'static' })
    }, 5000)

    it('неизвестный порт — 404', async () => {
      await expect(handle('PUT', '/api/ports/9', {})).rejects.toMatchObject({ status: 404 })
    })

    it('/api/net', async () => {
      expect(await handle('GET', '/api/net')).toMatchObject({
        mode: 'static', ip: '192.168.31.200', prefix: 24,
        current: { source: 'static', state: 'bound', ip: '192.168.31.200' },
      })
    })
  })
})
