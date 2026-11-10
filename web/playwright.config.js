// E2E-тесты страницы в mock-режиме: npm run test:e2e
// На ноутбуке один раз: npx playwright install chromium
import { defineConfig, devices } from '@playwright/test'

export default defineConfig({
  testDir: 'tests/e2e',
  timeout: 20_000,
  use: {
    baseURL: 'http://localhost:5179',
    trace: 'off',
    ...devices['Desktop Chrome'],
    viewport: { width: 1300, height: 900 },
  },
  webServer: {
    command: 'npx vite --mode mock --port 5179 --strictPort',
    url: 'http://localhost:5179',
    reuseExistingServer: true,
  },
})
