# AGENTS.md — stm32_moxa

Аналог MOXA NPort (Ethernet ↔ UART) на Nucleo-F767ZI, Zephyr v4.5.0.
7 UART-портов (6 на DMA, UART8 на IRQ), только TX/RX, один клиент на порт.
Raw TCP 4001–4007, RFC2217 5001–5007, shell на USART3 (ST-LINK VCP).
Статический IP 192.168.31.200.

## Правила для агентов

- Работать только внутри `~/work/stm32uart-moxa`. Git-репозиторий — `stm32_moxa/`, ветка `master`.
- Коммиты делает Дима. Его правки (например, в `uart_port.c` и `shell_cmds.c`) не откатывать, а править поверх.
- Команды для ноутбука пиши для fish (CachyOS).
- Сборка: `west build -b nucleo_f767zi stm32_moxa/app -d stm32_moxa/app/build`, прошивка: `west flash -d stm32_moxa/app/build -r openocd`.
- Тесты: `tests/unit` (gcc, без платы), `tests/hil` (pytest, без платы пропускаются).
- После каждого этапа смотреть отчёт сборки по FLASH/RAM и сверять с бюджетом ниже.

---

## План: веб-интерфейс на Vue

Статус: прошивка W0–W5 готова + live-параметры RFC2217-портов (cfg/active, автосброс к сохранённому) (2026-11-10, сборка: FLASH 346 692 B / 16.53%, RAM 177 548 B / 45.15%, DTCM 91 024 B / 69.45%). Hardware-проверка: HIL без loopback (test_config, test_shell, test_web с `test_rfc_live_baud_and_restore`, test_ws, test_telnet) — зелёный, 30 тестов; `test_ws_mon_tx_from_tcp` переделан, чтобы не зависеть от порядка кадров (loopback-эхо RX + гонка подписки монитора после ребута); `kernel thread stacks` в норме (http_server 1416/4096, web_ws 1936/4096, bridge — проверить после финального прогона, автосброс добавляет контекст в `client_close`, было 632/2048). Осталось: loopback-тесты (test_bridge, test_rfc2217, `port test`, baud/format) — на порту 1 обнаружен TX→RX эхо (2026-11-10, перемычка/петля), прогнать когда будет удобно. Фронт `web/` готов (daisyUI). Эталон вида — сам `web/` в `npm run dev:mock`. Старые макеты: на Pico https://claude.ai/artifact/P9tGYA9Y3f1D5T3PcFdMxX, со своим CSS https://claude.ai/artifact/518f9pdXzsAFftR2WS1oj4
Архитектура проекта: https://claude.ai/artifact/9JU12aPKoMut4FL6zmqLKf

### Принятые решения

- Сервер: штатный Zephyr HTTP server (`subsys/net/lib/http/`, `HTTP_SERVICE_DEFINE` / `HTTP_RESOURCE_DEFINE`), порт 80, без TLS.
- Фронт: Vue 3 + Vite. Без Pinia и Vue Router: хватит composables и якорей `#ports/#net/#mon`. График RX/TX рисуем сами в SVG, как в макете, без библиотек графиков.
- CSS: Tailwind 4 + daisyUI 5 (решение Димы 2026-11-08, вместо Pico: Pico показался слишком крупным и «квадратным», с полями по бокам). Темы `light`/`dark` через `data-theme` на `<html>`. Компактные размеры (`btn-sm`, `input-sm`, `table-sm`), ширина на весь экран. Своих стилей нет, кроме цветов RX/TX (`@theme` в `style.css`). Tailwind сканирует только `src/` (`source(".")`), иначе он подхватывает классы из `dist/`.
- Готовые элементы вместо самописных (решение 2026-11-08):
  - из daisyUI: `card`, `table table-sm table-zebra`, `badge badge-outline` (DMA/IRQ/raw/RFC), `join` (Static/DHCP, группа кнопок клиента), `toggle` (HEX, Пауза), `stats` (KPI), `tooltip`, `loading`, `status`, `navbar`, `swap` (тема), `floating-label` (вход);
  - монитор порта: `<pre>` с прокруткой, не xterm.js (≈60 КБ gzip, а интерактивный терминал не нужен);
  - график: SVG из макета (≈50 строк). uPlot (≈20 КБ gzip, оси и масштаб) только если понадобится, тогда пересмотреть бюджет.
- Сборка вшивается во flash как gzip через `generate_inc_file_for_target(... --gzip)` и отдаётся с `Content-Encoding: gzip`.
- Обмен: REST/JSON для настроек, один WebSocket `/ws` для живых счётчиков (1 Гц) и монитора порта.
- Доступ: логин и пароль, сессия в cookie. Telnet-shell с паролем, всегда включён (2026-11-09: тумблер убран, `/api/services` и ключа `moxa/telnet` нет).
- Настройки во flash: подсистема `settings`. Перед вебом переносим раздел настроек в конец flash (см. этап W0).
- Крупные буферы переносим в DTCM.
- Live-параметры RFC2217 (2026-11-10): `/api/ports` — `cfg` = сохранённое во flash, `active` = фактическое на UART, отдаётся только когда отличается (RFC2217-клиент снёс скорость/формат на лету). При отключении клиента порт сам возвращается к сохранённому: `client_close` (bridge.c) грузит `config_port_load` и при различии делает `uart_port_configure`, **до** очистки состояния клиента (иначе `config_apply_port` может реконфигурировать параллельно; если порт закрыт — пропускаем). `config_apply_port` после кика ждёт ухода клиента (≤200 мс). Shell `port list` — суффикс `[saved: <baud> <fmt>]` в конец строки при live ≠ сохранённому. Веб: кадр WS stats не меняется, пока есть клиент — поллинг `/api/ports` 1 Гц (merge client/cfg/active); в таблице колонка «Формат» показывает live-значение + бейдж «≠» (тултип «Сохранено: …»), в PortForm — подсказка «Сейчас работает: …». HIL: `test_rfc_live_baud_and_restore` — клиентский код SET-BAUDRATE = 1 (CPO_SET_BAUDRATE), эхо сервера несёт код 101 (+100 — только у сервера).

### Что поправить в макете под реальную прошивку

- «Биты данных»: только 7 и 8 (`line_cfg.data_bits`), 9 убрать. Стоп-биты 1, 1.5, 2.
- «Режим Raw/RFC2217» и «TCP-порт»: сейчас на каждом порту одновременно слушаются оба порта, 4001+n и 5001+n, а режим определяется тем, к какому подключился клиент. В таблице показываем оба порта и режим текущего клиента. Редактирование номеров TCP-портов и выключение порта — необязательный пункт этапа W2.
- «Макс. клиентов»: убрать, по решению проекта клиент на порт один (новый вытесняет старого). Вместо этого кнопка «Отключить клиента».
- «Таймаут простоя»: в прошивке его нет, переносим в бэклог.
- Скорости в Б/с считает браузер по разнице счётчиков, прошивка отдаёт только накопительные `uint32` (браузер учитывает переполнение).
- «Свободно RAM / CPU»: RAM берём из статистики стеков и куч, CPU через `CONFIG_SCHED_THREAD_USAGE`. Если выйдет дорого, показываем только uptime.
- Веб-порт в форме «Сеть» пока только для чтения (80, из Kconfig).

### Этапы

**W0. Подготовка (хвосты этапа 3) — готово** (0x180000–0x200000 в overlay, FCB; hardware-проверка W0.1/W0.6 pending).
1. Перенести раздел настроек. Сейчас `moxa_settings_partition` лежит по адресу `0x50000`, но в режиме single bank сектор 5 F767 занимает `0x40000–0x7FFFF`, так что 0x50000 не на границе сектора. Стирание этого сектора заденет код, как только прошивка перерастёт 256 КБ, а с вебом она перерастёт. Новое место — последние секторы по 256 КБ: `0x1C0000` (один сектор). Settings-бэкенду FCB нужен хотя бы один сектор под scratch, поэтому, скорее всего, придётся взять два: `0x180000–0x200000`. Проверить на железе.
2. Бэкенд. NVS не подходит: секторы больше 64 КБ, внутри у него 16-битные смещения. Оставляем FCB, который уже работает, или пробуем ZMS, если он в v4.5 поддерживает секторы по 256 КБ. API `settings_*` не меняется.
3. Модуль `config` (`app/src/config.c`): одна точка для всех настроек. Ключи: `moxa/port/<n>` (line_cfg и, позже, tcp-порты и enabled), `moxa/net` (mode, ip, prefix, gw, dns, hostname), `moxa/auth` (user, salt, sha256). Shell `port` и `net set` пишут через него. Команды `config save|reset|show`.
4. Слой сервисов: функции «применить настройку порта» (bridge_pause → close → configure → open → сохранить) и «применить сеть» выносим из `shell_cmds.c`/`net_cmds.c` в общий код. Shell и веб вызывают одно и то же, логику не дублируем.
5. DTCM (128 КБ с `0x20000000`, chosen `zephyr,dtcm`). Туда переносим RX/TX-кольца (7 × 2 × 4 КБ = 56 КБ), буферы монитора, JSON-буферы и стеки потоков веба (`__dtcm_bss_section` / `__dtcm_noinit_section` из `<zephyr/linker/section_tags.h>`). DMA-буферы остаются в nocache SRAM, как сейчас.
6. Telnet-shell + пароль на всех консолях — **готово** (hardware-проверка pending; `app/src/login.c`, `app/include/login.h`).
   - Штатный бэкенд `CONFIG_SHELL_BACKEND_TELNET`, порт 23, один клиент (второй бэкенд молча закрывает). Консоль всегда включена, on/off нет — штатный бэкенд.
   - Пароль общий на **всех** консолях (решение 2026-11-09: «и UART, общий логин на всех»). Механика: `CONFIG_SHELL_CMD_ROOT="login"` — shell-ядро само задаёт его каждой инстанции при init (race на старте нет), `CONFIG_SHELL_START_OBSCURED=y`. Root-команда глобальная (`shell_set_root_cmd`), допустимая семантика: один `login <pass>` на любой консоли открывает все консоли до ребута или `logout`.
   - Заблокированная консоль принимает только `login <pass>`: любая другая строка в select-режиме уходит в обработчик login как пароль, то есть «неизвестная команда» превращается в «incorrect password».
   - Хэш: SHA-256(salt‖pass), соль 16 байт из `sys_csrand_get`, запись `moxa/auth` = `{salt[16], hash[32]}` (user не храним — фиксированный; при сборке модуля `config` (п. 3) поле можно добавить). Без записи во flash действует `CONFIG_MOXA_DEFAULT_PASSWORD` ("admin"): соль новая каждый boot, хэш считается в RAM. `passwd <old> <new>` пишет запись (новый пароль + новая соль) и сразу обновляет копию в RAM — новый пароль работает без ребута (до этого фикса RAM-копия оставалась старой до reboot, HIL ловил это в `test_telnet`).
   - Крипто: mbedTLS 4.x в v4.5 — legacy `mbedtls_sha256()` удалён, используем PSA API `psa_hash_compute(PSA_ALG_SHA_256, …)`. Kconfig: `CONFIG_PSA_CRYPTO=y` (сам тянет `MBEDTLS`), `CONFIG_PSA_WANT_ALG_SHA_256=y` — ничего лишнего. PSA-ядро инициализируется в SYS_INIT. Модули: `mbedtls` + `tf-psa-crypto` (ядро криптографии в 4.x вынесено туда) в `west.yml` name-allowlist.
   - Команды: `login <pass>`, `logout` (снова блокирует, промпт `login: `), `passwd <old> <new>`. После 3+ неудач — растущий `k_sleep`. После успешного логина история shell чистится, а obscure и промпт переключаются на **всех** инстанциях (`STRUCT_SECTION_FOREACH(shell, …)`) — root-команда глобальная, промпт обязан следовать за ней (иначе разблокированная консоль остаётся с промптом `login: `).
   - Веб (W2) авторизует `/api/login` той же функцией `moxa_auth_check()` из `login.h`.
   - Потеря пароля: перепрошивка (рекавери-механизма нет).

**W1. Каркас HTTP — готово.**
- Kconfig: `HTTP_SERVER`, `HTTP_PARSER`, `HTTP_PARSER_URL`, `HTTP_SERVER_WEBSOCKET`, `WEBSOCKET`, `HTTP_SERVER_CAPTURE_HEADERS` (нужен Cookie), `HTTP_SERVER_RESOURCE_WILDCARD`, `JSON_LIBRARY`, `HTTP_SERVER_MAX_CLIENTS=4`, `HTTP_SERVER_CLIENT_BUFFER_SIZE=1024`, `HTTP_SERVER_STACK_SIZE` около 4096 (подобрать по `kernel stacks`).
- `sections-rom.ld` с `ITERABLE_SECTION_ROM(http_resource_desc_moxa_http, ...)` и `zephyr_linker_sources(SECTIONS ...)`. Образец: `samples/net/sockets/http_server` в v4.5.0.
- Страница-заглушка (gzip) на `/` и `GET /api/info`. Замерить flash и RAM.
- Приоритет потоков HTTP-сервера и `web_ws` ниже, чем у потоков моста: при нагрузке тормозит страница, а не UART. Включить `CONFIG_SCHED_THREAD_USAGE`, отдавать `cpu_pct` в `/api/info` и замерить нагрузку от веба (ожидание: меньше 1% без монитора, единицы процентов с монитором на 921600).
- Поднять лимиты сокетов (таблица ниже), особенно `ZVFS_POLL_MAX`: HTTP-сервер опрашивает все свои сокеты одним `poll`.

**W2. REST API и авторизация — готово** (HIL: `tests/hil/test_web.py`).
- Все эндпоинты из таблицы, обработчики в `app/src/web/`. Тело запроса приходит кусками, собираем (256 Б, `/api/config` — 1 КБ), разбираем `json_obj_parse`.
- Проверки: curl-сценарии и `tests/hil/test_web.py` (requests).

**W3. Приложение Vue — готово** (2026-11-08, dist 48 975 B gzip).
- `web/` с разметкой из макета: шапка (IP, MAC, uptime, FW, переключатель темы), таблица портов, форма порта, форма сети, график, монитор и экран входа.
- Фронт готов (2026-11-08), JS без TypeScript, проверен в mock-режиме. Сборка 48 975 B (≈47.8 КБ) gzip.
- Команды (fish): `cd ~/work/stm32uart-moxa/stm32_moxa/web; npm install` один раз; `npm run dev:mock` без платы (логин admin/admin); `env VITE_BOARD=192.168.31.200 npm run dev` с платой; `npm run build` → `dist/index.html` (коммитить вместе с исходниками).
- Mock (`src/api/mock.js`) реализует тот же API, что описан ниже. Это эталон для прошивки: формат JSON и кадров WebSocket брать оттуда.
- Интеграция в CMake (см. ниже) и проверка размера.

**W4. WebSocket: счётчики и монитор — готово** (HIL: `tests/hil/test_ws.py`, RX-тап — только вручную, нужна перемычка).
- Счётчики раз в секунду, график за 60 с на клиенте.
- Монитор: в `bridge.c` добавляется «отвод». Если на порт подписан монитор, байты RX и TX копируются в его кольцо (2 КБ). При переполнении данные теряются и растёт счётчик `mon_dropped`, мост не ждёт. Одновременно не больше одного монитора (позже можно два). Отправка из монитора в порт идёт через `uart_port_write`, байты смешиваются с потоком TCP-клиента, в интерфейсе об этом предупреждение.
- WebSocket-сокет после upgrade переходит к нашему потоку `web_ws` (`websocket_recv_msg` / `websocket_send_msg`).

**W5. Доводка — готово** (код и HIL; hardware-проверка pending, плата offline).
- Экспорт и импорт конфигурации: GET/PUT `/api/config` (формат — в таблице API). Сброс к заводским и перезагрузка — в W2.
- HIL-тесты: веб (`test_web.py`), WebSocket (`test_ws.py`, websocket-client), конфиг (`test_config.py`), telnet-логин (`test_telnet.py`) — написаны, не прогонялись (платы нет).
- Бэклог: фронт для экспорта/импорта конфигурации (во фронте `/api/config` нет), таймаут простоя, редактирование TCP-портов, OTA через MCUboot (место под слоты остаётся, если настройки лежат в конце flash).

### API

Все ответы в JSON. Порты в URL нумеруются с 1, как в shell. Ошибки: `{"error":"..."}` с кодами 400, 401, 404, 409.

| Метод | Путь | Тело / ответ |
|---|---|---|
| POST | `/api/login` | `{user, pass}` → 204, `Set-Cookie: sid=<128 бит>; HttpOnly; SameSite=Strict; Path=/` |
| POST | `/api/logout` | → 204 |
| GET | `/api/info` | `{fw, build, mac, ip, uptime_s, link:{up, speed, duplex}, ram:{used, total}, cpu_pct}` |
| GET | `/api/ports` | `[{n, uart, dma, cfg:{baud, bits, parity, stop}, active:{baud, bits, parity, stop}, raw_port, rfc_port, client:{ip, port, mode} \| null, stats:{rx, tx, rx_dropped, overrun, parity, framing, breaks}}]`. `cfg` — сохранённое во flash; `active` — фактическое на UART, есть только когда отличается от `cfg` (RFC2217-клиент поменял скорость/формат на лету; при отключении клиента порт сам возвращается к сохранённому, `active` пропадает) |
| PUT | `/api/ports/{n}` | `{baud, bits, parity:"N\|E\|O", stop:"1\|1.5\|2"}` → новое состояние порта. Применяет и сохраняет |
| POST | `/api/ports/{n}/kick` | отключить TCP-клиента |
| POST | `/api/ports/{n}/reset-stats` | обнулить счётчики |
| GET | `/api/net` | `{mode:"static\|dhcp", ip, prefix, gw, dns, hostname, web_port, current:{source:"static\|dhcp", state:"requesting\|bound", ip, prefix, gw, dns, lease_s?, server?}}`. `ip/prefix/gw/dns` — сохранённые статические настройки (хранятся и в режиме DHCP), `current` — фактический адрес интерфейса (в DHCP — полученный от сервера, `lease_s` — остаток аренды). `/api/info.ip` = `current.ip` |
| PUT | `/api/net` | то же без `web_port`. Ответ 200, сеть меняется через ≈0.5 с (k_work_delayable) |
| PUT | `/api/password` | `{old, new}` |
| POST | `/api/system/reboot` | ответ 202, перезагрузка через 0.5 с |
| POST | `/api/system/factory-reset` | стереть настройки и перезагрузиться |
| GET / PUT | `/api/config` | `{"version":1,"ports":[{"n":1,"baud":115200,"bits":8,"parity":"N","stop":"1"},...],"net":{"mode","ip","prefix","gw","dns","hostname"}}`. Записи портов плоские (JSON v4.5 не парсит вложенные объекты). PUT: `ports` и `net` опциональны, хотя бы одно; сначала полная предвалидация, потом `config_apply_port`/`config_apply_net`. Ответ 200 + новый экспорт. Пароль (`moxa/auth`) не экспортируется |
| WS | `/ws` | см. ниже |

Если wildcard-ресурсы окажутся неудобными, используем плоские пути вроде `PUT /api/port` с `n` в теле.

WebSocket `/ws` (авторизация по той же cookie, браузер отправляет её при upgrade):
- сервер → клиент, текст, раз в 1 с: `{"t":"stats","up":123,"p":[[rx,tx,client,err], ...]}` (компактно, без имён полей);
- клиент → сервер: `{"t":"mon","n":3}` подписаться, `{"t":"mon","n":0}` отписаться, `{"t":"send","n":3,"b64":"..."}` отправить в порт;
- сервер → клиент, бинарно: монитор `[u8 n][u8 dir 0=RX 1=TX][u32 ms][данные…]`.

### Безопасность

- TLS нет, значит пароль идёт открытым текстом. Это допустимо только в доверенной локальной сети, предупреждение есть в README и на экране входа.
- Пароль хранится как SHA-256(salt‖pass), соль 16 байт из `sys_csrand_get`. Хэш берём из PSA/mbedTLS в минимальной конфигурации (только SHA-256). Начальные учётные данные `admin/admin` из Kconfig, после первого входа веб просит их сменить.
- Сессии: до 4 штук, токен 128 бит, сессия закрывается после 30 мин простоя. После неудачного входа задержка 1 с.
- CSRF: `SameSite=Strict`, а запросы, которые что-то меняют, принимаются только с `Content-Type: application/json`.
- Статика (`/`) отдаётся без авторизации, секретов в ней нет. `/api/*` и `/ws` требуют сессию, кроме `/api/login`.

### Структура каталогов

```
stm32_moxa/
├── AGENTS.md
├── web/                        # Vue-проект, ГОТОВ (W3 фронт): node_modules/ и dist-mock/ в .gitignore, dist/index.html коммитится
│   ├── package.json            # vue; dev: vite 7, tailwindcss 4, @tailwindcss/vite, daisyui 5, @vitejs/plugin-vue, vite-plugin-singlefile
│   ├── vite.config.js          # singlefile, proxy /api и /ws на VITE_BOARD (по умолчанию 192.168.31.200)
│   ├── index.html
│   ├── scripts/size-check.mjs  # предупреждение > 75 КБ gzip, ошибка > 100
│   ├── dist/index.html         # то, что вшивается в прошивку
│   └── src/
│       ├── main.js, App.vue, format.js, style.css (Tailwind + daisyUI, цвета RX/TX)
│       ├── api/http.js         # REST, на 401 — экран входа
│       ├── api/ws.js           # /ws: stats и бинарные кадры монитора
│       ├── api/mock.js         # фиктивная плата для dev:mock, из обычной сборки вырезается
│       ├── composables/        # useBoard (общее состояние, вместо Pinia), useTheme
│       └── components/         # AppHeader, LoginView, PortTable, PortForm, NetForm,
│                               # TrafficChart, PortMonitor
├── app/
│   ├── CMakeLists.txt          # + web-сборка и gzip-inc
│   ├── sections-rom.ld         # iterable section для HTTP-ресурсов
│   ├── include/config.h, include/web.h
│   └── src/
│       ├── config.c            # settings: порты, сеть, auth
│       ├── login.c             # login/logout/passwd, moxa_auth_check
│       └── web/
│           ├── http_srv.c      # HTTP_SERVICE_DEFINE, статика, роутинг
│           ├── auth.c          # сессии, cookie, хэш пароля
│           ├── api_ports.c, api_net.c, api_sys.c, api_config.c
│           └── ws.c            # поток web_ws, счётчики и монитор
└── tests/hil/test_web.py, test_ws.py, test_config.py, test_telnet.py
```

### Интеграция сборки

- Vite собирает всё в один файл `web/dist/index.html` (vite-plugin-singlefile: JS и CSS встроены). Получается один ресурс, CMake не надо знать имена файлов с хэшами, браузер делает один запрос.
- Vite сам gzip не делает, сжимает только CMake, чтобы не сжать дважды.
- `app/CMakeLists.txt`:
  - опция `MOXA_WEB` (ON по умолчанию);
  - готовый `web/dist/index.html` лежит в git (решение 2026-11-08), поэтому `west build` и CLion собирают прошивку без Node. После правок фронта его пересобирают командой `npm run build` и коммитят вместе с исходниками;
  - опция `MOXA_WEB_BUILD` (OFF по умолчанию): `find_program(NPM npm)`, затем `add_custom_command(OUTPUT web/dist/index.html COMMAND ${NPM} --prefix ${WEB_DIR} run build DEPENDS <file(GLOB_RECURSE CONFIGURE_DEPENDS web/src/*, index.html, vite.config.js, package.json)>)`;
  - если `web/dist/index.html` нет, вшивается страница-заглушка «веб не собран»;
  - `generate_inc_file_for_target(app <index.html> ${ZEPHYR_BINARY_DIR}/include/generated/web/index.html.gz.inc --gzip)`;
  - в `http_srv.c`: `static const uint8_t index_gz[] = {#include "web/index.html.gz.inc"};` и ресурс `HTTP_RESOURCE_TYPE_STATIC` с `.content_encoding = "gzip"` и `.content_type = "text/html"`.
- `npm ci` запускается вручную один раз (`cd stm32_moxa/web; npm ci`), а не из CMake.
- `size-check.mjs` входит в `npm run build`: предупреждает выше 75 КБ gzip и падает выше 100 КБ.

### Сокеты

| Что | Сейчас | После веба |
|---|---|---|
| Мост: 7 × (raw listen + rfc listen + client) | 21 | 21 |
| HTTP: listen + 4 клиента + eventfd | — | 6 |
| WebSocket (сокет берётся у HTTP-клиента) | — | 0–1 |
| Telnet: listen + client | 2 | 2 |
| `NET_MAX_CONTEXTS` / `NET_MAX_CONN` | 30 | 36 |
| `ZVFS_OPEN_MAX` | 34 | 44 |
| `ZVFS_POLL_MAX` | 4 | 8 |

### Бюджет flash (оценка, уточнить по отчёту после W1 и W3)

| Часть | КБ |
|---|---|
| Прошивка после W5 + live-параметры RFC2217 (факт 2026-11-10: мост + telnet/login + веб целиком) | **339** |
| HTTP server + http_parser + websocket + json | 35–50 |
| SHA-256 (PSA/mbedTLS, минимум) | 5–10 |
| API, сессии, config, telnet | 15–25 |
| Веб-сборка gzip (факт: 49 212 B ≈ 48 КБ — Vue, приложение, Tailwind + daisyUI) | цель ≤75, предел 100 |
| **Итого** | **339 из 2048 (факт 16.53%, 2026-11-10)** |

Вывод: прошивка перейдёт границу 256 КБ (`0x40000`), поэтому перенос раздела настроек (W0.1) идёт до веба.

### Бюджет RAM (оценка)

| Часть | КБ | Где |
|---|---|---|
| Сейчас | ≈50% SRAM | SRAM |
| Стек HTTP-сервера | 4–6 | DTCM |
| Буферы 4 HTTP-клиентов × 1 КБ | 4 | SRAM (часть сервера) |
| Поток web_ws: стек и буферы | 4–5 | DTCM |
| Кольцо монитора | 2 | DTCM |
| JSON-буферы запросов и ответов | 2–3 | DTCM |
| Telnet: стек и буферы | 3–4 | SRAM |
| Сессии, auth | <1 | SRAM |
| **Прирост** | **≈20–25** | |
| Освобождается в SRAM переносом колец в DTCM | −56 | |

Факт после W5 (2026-11-10): SRAM 177 548 B (45.15%, было 61.3% до W0.5) — цель достигнута; DTCM 90 240 B (68.85% из 128 КБ) — чуть выше плана 70–75 КБ, запас есть.

### Открытые вопросы (проверить при реализации)

- Сколько секторов нужно settings-FCB и работает ли ZMS с секторами 256 КБ в v4.5 (выбрано 2, проверить на железе).
- Хватает ли текущих net_buf (96/96) при одновременной отдаче страницы и полной нагрузке на 7 портов.
- `HTTP_SERVER_STACK_SIZE=4096` и стек `web_ws` (4 КБ) — проверить по `kernel stacks` на железе.
