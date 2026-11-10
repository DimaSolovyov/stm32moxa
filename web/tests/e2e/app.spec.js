// Сценарии пользователя на фиктивной плате (src/api/mock.js).
import { expect, test } from '@playwright/test'

const row = (page, n) => page.locator('tbody tr').nth(n - 1)
const portForm = (page) => page.locator('section', { hasText: 'Настройки порта' })
const netForm = (page) => page.locator('#net')
const monitor = (page) => page.locator('#mon')

async function login(page) {
  await page.goto('/')
  await page.getByRole('button', { name: 'Войти' }).click()
  await expect(page.locator('tbody tr')).toHaveCount(7)
}

test('неверный пароль показывает ошибку', async ({ page }) => {
  await page.goto('/')
  await page.getByPlaceholder('Пароль').fill('wrong')
  await page.getByRole('button', { name: 'Войти' }).click()
  await expect(page.getByText('Неверный логин или пароль')).toBeVisible()
})

test('таблица портов и живые счётчики', async ({ page }) => {
  await login(page)
  await expect(row(page, 1)).toContainText('USART2')
  await expect(row(page, 1)).toContainText('4001 / 5001')
  await expect(row(page, 5)).toContainText('UART8')
  await expect(row(page, 5)).toContainText('IRQ')
  const rx = () => row(page, 1).locator('td').nth(5).textContent()
  const before = await rx()
  await expect.poll(rx, { timeout: 4000 }).not.toBe(before)
})

test('клик по строке переключает форму порта', async ({ page }) => {
  await login(page)
  await row(page, 5).click()
  const sel = portForm(page).locator('select')
  await expect(portForm(page)).toContainText('порт 5')
  await expect(sel.nth(0)).toHaveValue('19200')
  await expect(sel.nth(1)).toHaveValue('7')
  await expect(sel.nth(2)).toHaveValue('E')
  await expect(sel.nth(3)).toHaveValue('1')
})

test('смена чётности и стоп-битов видна в таблице', async ({ page }) => {
  await login(page)
  await row(page, 7).click()
  const sel = portForm(page).locator('select')
  await sel.nth(2).selectOption('O')
  await sel.nth(3).selectOption('1.5')
  await portForm(page).getByRole('button', { name: 'Применить' }).click()
  await expect(portForm(page)).toContainText('Сохранено')
  await expect(row(page, 7)).toContainText('38400 8O1.5')
  await row(page, 1).click()
  await row(page, 7).click()
  await expect(sel.nth(2)).toHaveValue('O')
  await expect(sel.nth(3)).toHaveValue('1.5')
})

test('отключить клиента', async ({ page }) => {
  await login(page)
  await row(page, 1).click()
  await portForm(page).getByRole('button', { name: 'Отключить' }).click()
  await expect(row(page, 1).locator('td').nth(4)).toHaveText('—')
  await expect(portForm(page).getByRole('button', { name: 'Отключить' })).toBeDisabled()
})

test('сеть: DHCP блокирует поля, неверный IP не принимается', async ({ page }) => {
  await login(page)
  const ip = netForm(page).locator('input').first()
  await netForm(page).getByRole('button', { name: 'DHCP' }).click()
  await expect(ip).toBeDisabled()
  await netForm(page).getByRole('button', { name: 'Статический' }).click()
  await ip.fill('192.168.31.300')
  await netForm(page).getByRole('button', { name: 'Применить' }).click()
  await expect(netForm(page)).toContainText('Проверьте адреса')
  await ip.fill('192.168.31.201')
  await netForm(page).getByRole('button', { name: 'Применить' }).click()
  await expect(netForm(page)).toContainText('Плата переходит на 192.168.31.201')
})

test('DHCP: показывается фактически полученный адрес', async ({ page }) => {
  await login(page)
  await netForm(page).getByRole('button', { name: 'DHCP' }).click()
  await expect(netForm(page)).toContainText('Адрес будет получен по DHCP после «Применить»')
  await netForm(page).getByRole('button', { name: 'Применить' }).click()
  await expect(netForm(page)).toContainText('Ожидание адреса от DHCP-сервера')
  await expect(netForm(page).locator('[data-test=dhcp-ip]')).toHaveText('192.168.31.57/24', { timeout: 6000 })
  await expect(netForm(page)).toContainText('аренда ещё 23 ч')
  await expect(netForm(page).locator('input').first()).toHaveValue('192.168.31.57')
  await expect(page.locator('header')).toContainText('192.168.31.57')
  // обратно на статический: поля снова редактируемые, со старыми значениями
  await netForm(page).getByRole('button', { name: 'Статический' }).click()
  await expect(netForm(page).locator('input').first()).toHaveValue('192.168.31.200')
  await expect(netForm(page).locator('input').first()).toBeEnabled()
})

test('монитор: отправка, ответ и HEX', async ({ page }) => {
  await login(page)
  const term = monitor(page).locator('pre')
  await monitor(page).getByPlaceholder('Отправить в порт').fill('AT')
  await monitor(page).getByPlaceholder('Отправить в порт').press('Enter')
  await expect(term).toContainText('TX → AT↵')
  await expect(term).toContainText('RX ← OK↵')
  await monitor(page).getByText('HEX').click()
  await expect(term).toContainText('41 54 0D 0A')
  await monitor(page).getByRole('button', { name: 'Очистить' }).click()
  await expect(term).not.toContainText('41 54')
})

test('тема и выход', async ({ page }) => {
  await login(page)
  const html = page.locator('html')
  const before = await html.getAttribute('data-theme')
  await page.locator('header .swap').click()
  await expect(html).not.toHaveAttribute('data-theme', before)
  await page.getByRole('button', { name: 'Выйти' }).click()
  await expect(page.getByRole('button', { name: 'Войти' })).toBeVisible()
})
