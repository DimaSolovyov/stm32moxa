# HIL-тесты stm32_moxa

Аппаратные тесты на pytest: эхо через мост UART↔TCP (raw и RFC2217 через
pyserial `rfc2217://`), команды shell `port`, веб (REST и WebSocket).
Без платы все тесты пропускаются (skip).

## Что нужно

- Перемычки TX–RX на тестируемых портах (по умолчанию порты 1 и 2).
- Плата в сети, IP виден в логе (`IPv4 address: ...`).
- USB ST-LINK: консоль shell, обычно `/dev/ttyACM0`.

## Запуск (fish)

```fish
source ~/work/stm32uart-moxa/.venv/bin/activate.fish
pip install -r tests/hil/requirements.txt
pytest tests/hil --host 192.168.31.200 --console /dev/ttyACM0 --ports 1,2
```

Опции: `--host` (или `MOXA_HOST`), `--console` (или `MOXA_CONSOLE`),
`--ports` — порты с перемычками, `--baud-console` (115200).
Без `--host` идут только тесты shell, без консоли — только тесты моста.

Пароль консоли: после загрузки все консоли (UART и telnet) принимают
только `login <pass>`, дефолт `admin` (`CONFIG_MOXA_DEFAULT_PASSWORD`).
HIL-фикстура делает `login admin` сама; если пароль менялся, тесты
shell пропускаются — войдите по UART и повторите. Тесты telnet
(`test_telnet.py`) в конце сами меняют пароль на `hil_tmp_123` и
возвращают `admin`, оставляя консоли заблокированными.
Ручная сессия: при старте введите `login admin`.

## Порты

| № | UART   | TX   | RX   | TCP raw | RFC2217 |
|---|--------|------|------|---------|---------|
| 1 | USART2 | PD5  | PD6  | 4001    | 5001    |
| 2 | USART6 | PG14 (D1) | PG9 (D0) | 4002    | 5002    |
| 3 | UART7  | PE8  | PE7  | 4003    | 5003    |
| 4 | UART5  | PC12 | PD2  | 4004    | 5004    |
| 5 | UART8  | PE1  | PE0  | 4005    | 5005    |
| 6 | USART1 | PB6  | PB15 | 4006    | 5006    |
| 7 | UART4  | PC10 | PC11 | 4007    | 5007    |

Порт 5 (UART8) работает на прерываниях, остальные через DMA.
