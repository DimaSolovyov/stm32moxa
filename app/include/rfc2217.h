/*
 * rfc2217: Telnet COM Port Control Option (RFC 2217), серверная сторона.
 *
 * Чистая логика протокола: без сокетов и без Zephyr, собирается и на ПК
 * (tests/unit). Наружу работает только через struct rfc2217_ops.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef MOXA_RFC2217_H_
#define MOXA_RFC2217_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Telnet */
#define TN_SE   240U
#define TN_SB   250U
#define TN_WILL 251U
#define TN_WONT 252U
#define TN_DO   253U
#define TN_DONT 254U
#define TN_IAC  255U

#define TN_OPT_BINARY   0U
#define TN_OPT_SGA      3U
#define TN_OPT_COM_PORT 44U

/* Команды COM-PORT-OPTION (client -> server; ответ сервера = cmd + 100) */
#define CPO_SIGNATURE          0U
#define CPO_SET_BAUDRATE       1U
#define CPO_SET_DATASIZE       2U
#define CPO_SET_PARITY         3U
#define CPO_SET_STOPSIZE       4U
#define CPO_SET_CONTROL        5U
#define CPO_NOTIFY_LINESTATE   6U
#define CPO_NOTIFY_MODEMSTATE  7U
#define CPO_FLOWCONTROL_SUSPEND 8U
#define CPO_FLOWCONTROL_RESUME 9U
#define CPO_SET_LINESTATE_MASK 10U
#define CPO_SET_MODEMSTATE_MASK 11U
#define CPO_PURGE_DATA         12U
#define CPO_SERVER_OFFSET      100U

/* Чётность и стоп-биты в кодировке RFC 2217 */
#define RFC_PARITY_NONE 1U
#define RFC_PARITY_ODD  2U
#define RFC_PARITY_EVEN 3U
#define RFC_STOP_1      1U
#define RFC_STOP_2      2U
#define RFC_STOP_1_5    3U

/*
 * Биты состояния линии на входе rfc2217_notify_linestate(). Значения
 * совпадают с LS_* из uart_port.h (проверяется в bridge.c).
 */
#define RFC2217_LS_OVERRUN 0x01U
#define RFC2217_LS_PARITY  0x02U
#define RFC2217_LS_FRAMING 0x04U
#define RFC2217_LS_BREAK   0x08U

#define RFC2217_SB_MAX 64

struct rfc2217_ops {
	/* Ответы и переговоры в сокет */
	void (*net_send)(void *ud, const uint8_t *b, size_t n);
	/* Чистые данные в UART; возвращает, сколько принято */
	size_t (*uart_write)(void *ud, const uint8_t *b, size_t n);
	/* 0 = применено */
	int (*set_baud)(void *ud, uint32_t baud);
	int (*set_format)(void *ud, uint8_t datasize, uint8_t parity_rfc, uint8_t stop_rfc);
	void (*get_cfg)(void *ud, uint32_t *baud, uint8_t *datasize, uint8_t *parity_rfc,
			uint8_t *stop_rfc);
	void (*purge)(void *ud, bool rx, bool tx);
	int (*set_break)(void *ud, bool on);
	/* FLOWCONTROL-SUSPEND / RESUME */
	void (*suspend)(void *ud, bool on);
};

struct rfc2217 {
	const struct rfc2217_ops *ops;
	void *ud;
	int idx;

	uint8_t state;   /* состояние парсера */
	uint8_t verb;    /* DO/DONT/WILL/WONT в ожидании опции */
	uint8_t sb[RFC2217_SB_MAX];
	size_t sb_len;
	bool sb_overflow;

	uint8_t linestate_mask;
	uint8_t modemstate_mask;
	bool brk;

	uint8_t us;      /* биты опций, включённых у нас (WILL) */
	uint8_t him;     /* биты опций, включённых у клиента (DO) */
	uint8_t refused_do[32];   /* неподдерживаемые DO, на которые уже ответили WONT */
	uint8_t refused_will[32]; /* неподдерживаемые WILL, на которые уже ответили DONT */
};

void rfc2217_init(struct rfc2217 *c, const struct rfc2217_ops *ops, void *ud, int idx);

/* Стартовые переговоры: WILL/DO BINARY, WILL/DO SGA, WILL COM-PORT */
void rfc2217_start(struct rfc2217 *c);

/*
 * Данные из сети. Чистые данные уходят в uart_write, команды обрабатываются.
 * Возвращает, сколько входных байт обработано. Если uart_write принял
 * меньше, разбор останавливается; остаток вызывающий передаст позже.
 */
size_t rfc2217_input(struct rfc2217 *c, const uint8_t *in, size_t n);

/*
 * UART -> сеть: копирует in в out, удваивая 0xFF. В *consumed пишет,
 * сколько входных байт поместилось. Возвращает длину out.
 */
size_t rfc2217_escape(const uint8_t *in, size_t n, uint8_t *out, size_t out_cap,
		      size_t *consumed);

/* Биты RFC2217_LS_* -> NOTIFY-LINESTATE с учётом маски клиента */
void rfc2217_notify_linestate(struct rfc2217 *c, uint8_t ls_bits);

#ifdef __cplusplus
}
#endif

#endif /* MOXA_RFC2217_H_ */
