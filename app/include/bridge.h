/*
 * bridge: мост UART <-> TCP, как NPort "TCP Server" и "RFC2217" режимы.
 * Порт idx слушает TCP 4001 + idx (raw) и 5001 + idx (RFC2217), клиент на
 * порт один на оба слушателя, новый вытесняет старого.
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

/* Клиент "1.2.3.4:5678 raw" / "1.2.3.4:5678 rfc" или "-", если клиента нет. */
int bridge_client_str(int idx, char *buf, size_t n);

/* Режим клиента (когда клиент подключён). */
enum bridge_client_mode {
	BRIDGE_CLIENT_NONE = 0,
	BRIDGE_CLIENT_RAW,
	BRIDGE_CLIENT_RFC,
};

/*
 * Отключить TCP-клиента (kick): поток порта закроет сокет на следующей
 * итерации цикла (2-20 мс), client_fd никто другой не трогает.
 * 0 — ok, -EINVAL — порт вне диапазона.
 */
int bridge_client_kick(int idx);

/*
 * Данные о клиенте: 0 — клиент есть, -ENOTCONN — клиента нет.
 * ip — 4 октета a.b.c.d, port — host-порядок, mode — RAW/RFC.
 */
int bridge_client_info(int idx, uint8_t ip[4], uint16_t *port,
		       enum bridge_client_mode *mode);

/* TCP-порт моста в режиме raw: 4001 + idx */
uint16_t bridge_tcp_port(int idx);

/* TCP-порт моста в режиме RFC2217: 5001 + idx */
uint16_t bridge_rfc2217_port(int idx);

/*
 * Пауза моста на порту (например, на время "port test"): поток не читает
 * RX-кольцо, не очищает его и не читает из сети. Приём и вытеснение
 * клиентов продолжают работать. Снятие паузы ничего не очищает.
 */
void bridge_pause(int idx, bool on);

#endif /* MOXA_BRIDGE_H_ */
