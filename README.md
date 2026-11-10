# stm32_moxa

Аналог MOXA NPort (Ethernet ↔ UART) на Nucleo-F767ZI, Zephyr v4.5.0.
7 UART-портов, на каждом raw TCP (4001–4007) и RFC2217 (5001–5007), shell на USART3 (ST-LINK VCP).

Все команды ниже для fish (CachyOS). Рабочая папка: `~/work/stm32uart-moxa`.

## 1. Что поставить один раз

```fish
sudo pacman -S --needed git cmake ninja dtc python python-pip gcc openocd picocom
sudo usermod -aG uucp $USER     # доступ к /dev/ttyACM0 без sudo, нужен перелогин
```

Для веба (только если правишь интерфейс): `sudo pacman -S --needed nodejs npm`.

## 2. Рабочая область west

Структура:

```
~/work/stm32uart-moxa/
├── .venv/          Python: west и зависимости Zephyr
├── .west/          конфиг west (manifest = stm32_moxa/west.yml)
├── zephyr/         Zephyr v4.5.0
├── modules/        cmsis, cmsis_6, hal_stm32, mbedtls (только нужное для F7)
└── stm32_moxa/     этот репозиторий
```

С нуля:

```fish
mkdir -p ~/work/stm32uart-moxa
cd ~/work/stm32uart-moxa
git clone <путь или url репозитория> stm32_moxa

python -m venv .venv
source .venv/bin/activate.fish
pip install west

west init -l stm32_moxa        # манифест берётся из stm32_moxa/west.yml
west update                    # скачает zephyr и модули
west zephyr-export
pip install -r zephyr/scripts/requirements.txt
```

Zephyr SDK (тулчейн `arm-zephyr-eabi`), ставится в `~/zephyr-sdk-1.0.1`:

```fish
west sdk install --version 1.0.1 --install-dir ~/zephyr-sdk-1.0.1 -t arm-zephyr-eabi
```

В каждом новом терминале перед работой:

```fish
cd ~/work/stm32uart-moxa
source .venv/bin/activate.fish
```

## 3. Сборка прошивки

```fish
west build -b nucleo_f767zi stm32_moxa/app -d stm32_moxa/app/build
```

- Пересобрать с нуля (после правок `prj.conf`, overlay или `Kconfig`): добавить `-p`.
- В конце сборки печатается расход FLASH и RAM. Сравнивай его с бюджетом в `AGENTS.md`.
- Результат: `stm32_moxa/app/build/zephyr/zephyr.{elf,hex,bin}`.

## 4. Прошивка и консоль

Плата подключена по USB (встроенный ST-LINK V2.1):

```fish
west flash -d stm32_moxa/app/build -r openocd
picocom -b 115200 /dev/ttyACM0      # выход: Ctrl+A, затем Ctrl+X
```

Полезное в shell:

```
net show                                      # текущий адрес
net set static 192.168.31.200/24 192.168.31.1 # статический IP, сохраняется во flash
net set dhcp
net reset                                     # заводской адрес из overlay (192.168.31.10)
port list                                     # порты и их параметры
port stats 1                                  # счётчики порта 1 (port stats 1 reset — сбросить)
port set 1 baud 9600                          # скорость
port set 1 format 8E1                         # формат кадра
port test all                                 # loopback-тест, нужны перемычки TX–RX
```

## 5. CLion

Открыть `stm32_moxa/app`. В нём есть `CMakePresets.json`, пресет `nucleo_f767zi`, сборка идёт в `~/work/stm32uart-moxa/build-clion`.
Пресет ждёт SDK в `~/zephyr-sdk-1.0.1` и `.venv` в корне рабочей области.
Прошивка: конфигурация Zephyr West, в Flash/Debug options указать `-r openocd`.

## 6. Веб-интерфейс

Исходники лежат в `web/`, подробности в [web/README.md](web/README.md). Коротко:

```fish
cd ~/work/stm32uart-moxa/stm32_moxa/web
npm install           # один раз
npm run dev:mock      # посмотреть без платы, логин admin/admin
npm run build         # web/dist/index.html — его вшивает прошивка
```

`web/dist/index.html` коммитится, поэтому для сборки прошивки Node не нужен.

> На 2026-11-09 вшивание веба в прошивку и HTTP-сервер на плате ещё не сделаны (этапы W0–W2, W4 в `AGENTS.md`).

## 7. Тесты

```fish
cd ~/work/stm32uart-moxa/stm32_moxa
source ../.venv/bin/activate.fish
pip install -r tests/hil/requirements.txt          # pytest, pyserial

pytest tests/unit                                  # RFC2217 на ПК (gcc), без платы
pytest tests/hil --host 192.168.31.200 --console /dev/ttyACM0 --ports 1,2   # на плате
```

Для HIL нужны перемычки TX–RX на тестируемых портах, подробности в [tests/hil/README.md](tests/hil/README.md).
Без платы HIL-тесты пропускаются.

Тесты веба: `cd web; npm test; npm run test:e2e` (см. web/README.md).

## Порты

| № | UART   | TX   | RX   | TCP raw | RFC2217 | |
|---|--------|------|------|---------|---------|---|
| 1 | USART2 | PD5  | PD6  | 4001 | 5001 | DMA |
| 2 | USART6 | PG14 (D1) | PG9 (D0) | 4002 | 5002 | DMA |
| 3 | UART7  | PE8  | PE7  | 4003 | 5003 | DMA |
| 4 | UART5  | PC12 | PD2  | 4004 | 5004 | DMA |
| 5 | UART8  | PE1  | PE0  | 4005 | 5005 | прерывания |
| 6 | USART1 | PB6  | PB15 | 4006 | 5006 | DMA |
| 7 | UART4  | PC10 | PC11 | 4007 | 5007 | DMA |

Уровни TTL 3.3 В, только TX/RX. Один клиент на порт: новый вытесняет старого.
