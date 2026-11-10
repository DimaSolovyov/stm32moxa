// Сборка в один файл dist/index.html (JS и CSS встроены).
// Прошивка вшивает его через generate_inc_file_for_target(... --gzip).
//
//   npm run dev        — dev-сервер, /api и /ws проксируются на плату
//                        (адрес платы: VITE_BOARD=192.168.31.200)
//   npm run dev:mock   — без платы, фиктивные данные (src/api/mock.js)
//   npm run build      — dist/index.html + проверка размера
import { defineConfig, loadEnv } from 'vite'
import vue from '@vitejs/plugin-vue'
import tailwindcss from '@tailwindcss/vite'
import { viteSingleFile } from 'vite-plugin-singlefile'

export default defineConfig(({ mode }) => {
  const env = loadEnv(mode, process.cwd(), '')
  const board = env.VITE_BOARD || '192.168.31.200'
  return {
    plugins: [vue(), tailwindcss(), viteSingleFile({ removeViteModuleLoader: true })],
    build: {
      target: 'es2020',
      assetsInlineLimit: 100000000,
      cssCodeSplit: false,
      reportCompressedSize: true,
    },
    server: {
      proxy: mode === 'mock' ? undefined : {
        '/api': { target: `http://${board}`, changeOrigin: true },
        '/ws': { target: `ws://${board}`, ws: true },
      },
    },
  }
})
