// Проверка размера веб-сборки после gzip (так она ляжет во flash).
import { readFileSync } from 'node:fs'
import { gzipSync } from 'node:zlib'

const WARN_KB = 75
const FAIL_KB = 100
const file = process.argv[2] || 'dist/index.html'
const raw = readFileSync(file)
const gz = gzipSync(raw, { level: 9 }).length / 1024
const msg = `${file}: ${(raw.length / 1024).toFixed(1)} КБ, gzip ${gz.toFixed(1)} КБ (предупреждение > ${WARN_KB}, ошибка > ${FAIL_KB})`
if (gz > FAIL_KB) { console.error('ОШИБКА ' + msg); process.exit(1) }
console.log((gz > WARN_KB ? 'ВНИМАНИЕ ' : 'OK ') + msg)
