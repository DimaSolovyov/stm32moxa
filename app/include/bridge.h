/*
 * bridge: мост UART <-> TCP (raw TCP server, как NPort "TCP Server mode").
 * Порт idx слушает TCP 4001 + idx, один клиент на порт, новый вытесняет старого.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef MOXA_BRIDGE_H_
#define MOXA_BRIDGE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Запускает по потоку на каждый порт uart_port. */
int bridge_init(void);

/* Адрес клиента "1.2.3.4:5678" или "-", если клиента нет. */
int bridge_client_str(int idx, char *buf, size_t n);

/* TCP-порт моста: 4001 + idx */
uint16_t bridge_tcp_port(int idx);

/*
 * Пауза моста на порту (например, на время "port test"): поток не читает
 * RX-кольцо, не очищает его и не читает из сети. Приём и вытеснение
 * клиентов продолжают работать. Снятие паузы ничего не очищает.
 */
void bridge_pause(int idx, bool on);

#endif /* MOXA_BRIDGE_H_ */
