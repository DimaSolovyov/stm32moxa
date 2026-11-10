import { describe, expect, it } from 'vitest'
import { delta32, fmtLine, fmtShort, fmtUptime, parseSendInput, toHex, toVis } from '../../src/format.js'

describe('format', () => {
  it('fmtShort: единицы, К, М', () => {
    expect(fmtShort(0)).toBe('0')
    expect(fmtShort(999)).toBe('999')
    expect(fmtShort(1500)).toBe('1.5 К')
    expect(fmtShort(2_340_000)).toBe('2.34 М')
  })

  it('fmtUptime', () => {
    expect(fmtUptime(0)).toBe('0d 00:00:00')
    expect(fmtUptime(2 * 86400 + 4 * 3600 + 17 * 60 + 9)).toBe('2d 04:17:09')
  })

  it('fmtLine собирает формат линии', () => {
    expect(fmtLine({ bits: 8, parity: 'N', stop: '1' })).toBe('8N1')
    expect(fmtLine({ bits: 7, parity: 'E', stop: '1.5' })).toBe('7E1.5')
  })

  it('delta32 учитывает переполнение uint32', () => {
    expect(delta32(150, 100)).toBe(50)
    expect(delta32(10, 0xfffffff0)).toBe(26)
    expect(delta32(5, 5)).toBe(0)
  })

  it('toHex и toVis', () => {
    const b = Uint8Array.from([0x41, 0x54, 0x0d, 0x0a, 0x02])
    expect(toHex(b)).toBe('41 54 0D 0A 02')
    expect(toVis(b)).toBe('AT↵·')
  })

  it('parseSendInput раскрывает \\r \\n \\xNN и добавляет конец строки', () => {
    expect(Array.from(parseSendInput('AT', '\r\n'))).toEqual([0x41, 0x54, 0x0d, 0x0a])
    expect(Array.from(parseSendInput('\\x1B[0m'))).toEqual([0x1b, 0x5b, 0x30, 0x6d])
    expect(Array.from(parseSendInput('a\\rb\\n', ''))).toEqual([0x61, 0x0d, 0x62, 0x0a])
  })
})
