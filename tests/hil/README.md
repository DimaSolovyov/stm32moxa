# HIL-тесты stm32_moxa

Аппаратные тесты на pytest: эхо через мост UART↔TCP и команды shell `port`.
Без платы все тесты пропускаются (skip).

## Что нужно

- Перемычки TX–RX на тестируемых портах (по умолчанию порты 1 и 2).
- Плата в сети, IP виден в логе (`IPv4 address: ...`).
- USB ST-LINK: консоль shell, обычно `/dev/ttyACM0`.

## Запуск (fish)

```fish
source ~/work/stm32uart-moxa/.venv/bin/activate.fish
pip install -r tests/hil/requirements.txt
pytest tests/hil --host 192.168.1.50 --console /dev/ttyACM0 --ports 1,2
```

Опции: `--host` (или `MOXA_HOST`), `--console` (или `MOXA_CONSOLE`),
`--ports` — порты с перемычками, `--baud-console` (115200).
Без `--host` идут только тесты shell, без консоли — только тесты моста.

## Порты

| № | UART   | TX   | RX   | TCP  |
|---|--------|------|------|------|
| 1 | USART2 | PD5  | PD6  | 4001 |
| 2 | USART6 | PG14 (D1) | PG9 (D0) | 4002 |
| 3 | UART7  | PE8  | PE7  | 4003 |
| 4 | UART5  | PC12 | PD2  | 4004 |
| 5 | UART8  | PE1  | PE0  | 4005 |
| 6 | USART1 | PB6  | PB15 | 4006 |
| 7 | UART4  | PC10 | PC11 | 4007 |

Порт 5 (UART8) работает на прерываниях, остальные через DMA.
