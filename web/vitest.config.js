// Unit-тесты: npm test. Режим mock, чтобы API отвечал фиктивная плата (src/api/mock.js).
import { defineConfig } from 'vitest/config'
import vue from '@vitejs/plugin-vue'

export default defineConfig({
  plugins: [vue()],
  test: {
    environment: 'happy-dom',
    include: ['tests/unit/**/*.test.js'],
    env: { VITE_MOCK: '1' },
  },
})
