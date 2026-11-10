/*
 * uart_port: единственный модуль, который работает с UART напрямую.
 *
 * Каждый логический порт (1..N в shell, 0..N-1 в коде) описан в devicetree
 * узлом compatible = "moxa,serial-ports". Если у UART в devicetree есть
 * dmas, порт работает через async API (DMA), иначе через прерывания.
 *
 * Данные идут через два кольцевых буфера на порт:
 *   RX: UART -> rx ring -> uart_port_read()
 *   TX: uart_port_write() -> tx ring -> UART
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef MOXA_UART_PORT_H_
#define MOXA_UART_PORT_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/sys/util_macro.h>

#ifdef __cplusplus
extern "C" {
#endif

enum lc_parity {
	LC_PARITY_NONE = 0,
	LC_PARITY_ODD,
	LC_PARITY_EVEN,
};

enum lc_stop {
	LC_STOP_1 = 0,
	LC_STOP_1_5,
	LC_STOP_2,
};

enum lc_flow {
	LC_FLOW_NONE = 0,
	LC_FLOW_XONXOFF, /* программный, обрабатывается выше (этап 3) */
};

/* Параметры линии. Только TX/RX, без аппаратных линий управления. */
struct line_cfg {
	uint32_t baud;
	uint8_t data_bits; /* 7 или 8 */
	uint8_t parity;    /* enum lc_parity */
	uint8_t stop_bits; /* enum lc_stop */
	uint8_t flow;      /* enum lc_flow */
};

struct port_stats {
	uint32_t rx_bytes;    /* принято с линии */
	uint32_t tx_bytes;    /* отправлено в линию */
	uint32_t rx_dropped;  /* не влезло в rx ring */
	uint32_t overrun;
	uint32_t parity_err;
	uint32_t framing_err;
	uint32_t breaks;
};

/* Биты состояния линии (для RFC2217 NOTIFY-LINESTATE), сбрасываются при чтении */
#define LS_OVERRUN BIT(0)
#define LS_PARITY  BIT(1)
#define LS_FRAMING BIT(2)
#define LS_BREAK   BIT(3)

/*
 * Вызывается, когда пришли данные, освободилось место в TX или изменилось
 * состояние линии. ВНИМАНИЕ: вызывается из прерывания, внутри можно только
 * разбудить поток (k_sem_give, k_poll_signal_raise, k_work_submit и т.п.).
 */
typedef void (*uart_port_notify_t)(int idx, void *user_data);

int uart_port_count(void);
const char *uart_port_name(int idx); /* "usart2" и т.п. */
bool uart_port_is_dma(int idx);
bool uart_port_is_open(int idx);

int uart_port_open(int idx, const struct line_cfg *cfg,
		   uart_port_notify_t cb, void *user_data);
void uart_port_close(int idx);

/* Смена параметров на лету */
int uart_port_configure(int idx, const struct line_cfg *cfg);
int uart_port_get_cfg(int idx, struct line_cfg *cfg);

/* Неблокирующие: возвращают, сколько байт реально записано/прочитано */
size_t uart_port_write(int idx, const uint8_t *buf, size_t len);
size_t uart_port_read(int idx, uint8_t *buf, size_t len);
size_t uart_port_rx_avail(int idx);
size_t uart_port_tx_space(int idx);
bool uart_port_tx_idle(int idx);

/*
 * Break (RFC2217 SET-CONTROL). on = true шлёт один аппаратный break
 * длиной в кадр, on = false ничего не делает (длинный break на будущее).
 */
int uart_port_set_break(int idx, bool on);

uint8_t uart_port_line_state(int idx); /* читает и сбрасывает LS_* */
void uart_port_purge(int idx, bool rx, bool tx);
void uart_port_stats(int idx, struct port_stats *out, bool reset);

/* "8N1", "7E2", "8O1.5" <-> struct line_cfg */
int line_cfg_parse_format(const char *s, struct line_cfg *cfg);
void line_cfg_format(const struct line_cfg *cfg, char *buf, size_t n);

/*
 * Различаются ли параметры, которые может менять RFC2217-клиент
 * (baud/bits/parity/stop). flow на лету не меняется, в сравнение
 * не входит.
 */
static inline bool line_cfg_diff(const struct line_cfg *a, const struct line_cfg *b)
{
	return a->baud != b->baud || a->data_bits != b->data_bits ||
	       a->parity != b->parity || a->stop_bits != b->stop_bits;
}

#ifdef __cplusplus
}
#endif

#endif /* MOXA_UART_PORT_H_ */
