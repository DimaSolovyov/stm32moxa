# web — веб-интерфейс stm32_moxa

Vue 3 + Vite + Tailwind 4 + daisyUI 5. Собирается в **один файл** `dist/index.html`
(JS и CSS встроены внутрь), который потом вшивается в прошивку.

## Что нужно

- Node.js 20+ и npm (`node -v`, `npm -v`). На CachyOS: `sudo pacman -S nodejs npm`.
- Один раз после клонирования и после каждого изменения `package.json` нужно поставить зависимости:

```fish
cd ~/work/stm32uart-moxa/stm32_moxa/web
npm install
```

`npm install` кладёт пакеты в `node_modules/`, эта папка в git не попадает.

## Разработка

Без платы, с фиктивными данными (логин `admin` / `admin`):

```fish
npm run dev:mock
```

С настоящей платой. Запросы `/api` и `/ws` проксируются на неё:

```fish
env VITE_BOARD=192.168.31.200 npm run dev
```

В обоих случаях открыть адрес, который покажет Vite (обычно http://localhost:5173).
Правки в `src/` подхватываются сразу, перепрошивать плату не нужно.

## Сборка

```fish
npm run build
```

Результат: `dist/index.html`. Скрипт `scripts/size-check.mjs` выводит его размер в gzip
(ровно столько ляжет во flash): выше 75 КБ печатает предупреждение, выше 100 КБ сборка падает.

## Тесты

```fish
npm test                       # unit (Vitest): форматирование, состояние, форма порта, контракт API на mock
npx playwright install chromium   # один раз, для e2e
npm run test:e2e               # e2e (Playwright): сценарии на странице в mock-режиме
```

Unit-тесты лежат в `tests/unit/`, e2e — в `tests/e2e/`. E2E сам запускает `vite --mode mock` на порту 5179.

## Куда класть результат

Никуда копировать не нужно. `dist/index.html` остаётся на месте, в `stm32_moxa/web/dist/`, и **коммитится в git**
вместе с исходниками, поэтому:

- прошивка (`west build`, CLion) собирается без Node: CMake берёт готовый `web/dist/index.html`;
- после правок веба: `npm run build`, затем закоммитить `src/…` и `dist/index.html` вместе, затем пересобрать и прошить плату.

Как файл попадает в прошивку (`app/CMakeLists.txt`):

```cmake
generate_inc_file_for_target(app ${WEB_DIR}/dist/index.html
    ${ZEPHYR_BINARY_DIR}/include/generated/web/index.html.gz.inc --gzip)
```

HTTP-сервер Zephyr отдаёт его на `/` с заголовком `Content-Encoding: gzip`.

> Статус на 2026-11-08: фронт готов, а прошивочная часть (HTTP-сервер, API, вшивание файла в CMake)
> ещё не сделана, это этапы W0–W2 и W4 в `../AGENTS.md`. Пока страница работает только в `dev:mock`.

## Структура

```
src/
  main.js, App.vue      точка входа, раскладка страницы
  style.css             Tailwind + daisyUI, цвета RX/TX
  format.js             форматирование чисел, uptime
  api/http.js           REST-клиент, на 401 показывает экран входа
  api/ws.js             WebSocket /ws: счётчики и монитор порта
  api/mock.js           фиктивная плата для dev:mock (в сборку не попадает)
  composables/          useBoard (общее состояние), useTheme
  components/           AppHeader, LoginView, PortTable, PortForm,
                        NetForm, TrafficChart, PortMonitor
```

API, который ждёт фронт, описан в `../AGENTS.md` (раздел «API»). `src/api/mock.js` отвечает
ровно в этом формате, так что его можно брать как образец при написании прошивки.
