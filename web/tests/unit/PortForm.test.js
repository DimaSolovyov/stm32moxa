// Форма порта: выпадающие списки чётности и стоп-битов.
import { beforeAll, describe, expect, it } from 'vitest'
import { flushPromises, mount } from '@vue/test-utils'
import { post } from '../../src/api/http.js'
import { board, loadAll } from '../../src/composables/useBoard.js'
import PortForm from '../../src/components/PortForm.vue'

const opts = (sel) => sel.findAll('option').map((o) => [o.element.value, o.text()])
const wait = (ms) => new Promise((r) => setTimeout(r, ms))

describe('PortForm', () => {
  beforeAll(async () => {
    await post('/api/login', { user: 'admin', pass: 'admin' })
    await loadAll()
  })

  it('варианты в списках', () => {
    const w = mount(PortForm, { props: { n: 1 } })
    const [, bits, parity, stop] = w.findAll('select')
    expect(opts(bits).map((o) => o[0])).toEqual(['7', '8'])
    expect(opts(parity)).toEqual([['N', 'None'], ['E', 'Even'], ['O', 'Odd']])
    expect(opts(stop).map((o) => o[0])).toEqual(['1', '1.5', '2'])
  })

  it('показывает настройки выбранного порта и переключается', async () => {
    const w = mount(PortForm, { props: { n: 5 } }) // 19200 7E1
    const vals = () => w.findAll('select').map((s) => s.element.value)
    expect(vals()).toEqual(['19200', '7', 'E', '1'])
    await w.setProps({ n: 7 }) // 38400 8N2
    expect(vals()).toEqual(['38400', '8', 'N', '2'])
  })

  it('Применить сохраняет чётность и стоп-биты', async () => {
    const w = mount(PortForm, { props: { n: 4 } })
    const [, , parity, stop] = w.findAll('select')
    await parity.setValue('O')
    await stop.setValue('1.5')
    await w.find('form').trigger('submit')
    await wait(250)
    await flushPromises()
    expect(board.ports[3].cfg.parity).toBe('O')
    expect(board.ports[3].cfg.stop).toBe('1.5')
    expect(w.text()).toContain('Сохранено')
  })

  it('Отмена возвращает значения порта', async () => {
    const w = mount(PortForm, { props: { n: 2 } })
    const parity = w.findAll('select')[2]
    await parity.setValue('E')
    await w.findAll('button').find((b) => b.text() === 'Отмена').trigger('click')
    expect(parity.element.value).toBe(board.ports[1].cfg.parity)
  })
})
