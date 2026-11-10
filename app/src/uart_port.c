/*
 * uart_port: порты UART с двумя бэкендами.
 *   - DMA (UART async API): если у UART в devicetree есть dmas.
 *   - прерывания (interrupt-driven API): иначе (на этой плате UART8).
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/linker/section_tags.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/ring_buffer.h>

#include <stm32_ll_usart.h>

#include "uart_port.h"

LOG_MODULE_REGISTER(uart_port, LOG_LEVEL_INF);

#define PORTS_NODE DT_COMPAT_GET_ANY_STATUS_OKAY(moxa_serial_ports)

#if !DT_NODE_EXISTS(PORTS_NODE)
#error "devicetree: нет узла compatible = \"moxa,serial-ports\" (см. boards/*.overlay)"
#endif

#define RING_SIZE     CONFIG_MOXA_RING_SIZE
#define DMA_CHUNK     CONFIG_MOXA_DMA_CHUNK
#define RX_TIMEOUT_US CONFIG_MOXA_RX_TIMEOUT_US

/* --- Таблицы, построенные из devicetree ------------------------------- */

#define PORT_DEV(child)    DEVICE_DT_GET(DT_PHANDLE(child, uart)),
#define PORT_HAS_DMA(child) DT_NODE_HAS_PROP(DT_PHANDLE(child, uart), dmas),
#define PORT_REG(child)    DT_REG_ADDR(DT_PHANDLE(child, uart)),
#define PORT_LABELS(child) DT_NODELABEL_STRING_ARRAY(DT_PHANDLE(child, uart)),

static const struct device *const port_devs[] = {
	DT_FOREACH_CHILD_STATUS_OKAY(PORTS_NODE, PORT_DEV)
};

static const bool port_has_dma[] = {
	DT_FOREACH_CHILD_STATUS_OKAY(PORTS_NODE, PORT_HAS_DMA)
};

/* Адреса регистров USART: нужны для break (LL), в UART API его нет */
static const uintptr_t port_regs[] = {
	DT_FOREACH_CHILD_STATUS_OKAY(PORTS_NODE, PORT_REG)
};

static const char *const port_labels[][4] = {
	DT_FOREACH_CHILD_STATUS_OKAY(PORTS_NODE, PORT_LABELS)
};

#define NPORTS ARRAY_SIZE(port_devs)

/* DMA-буферы обязаны лежать в некэшируемой памяти (у Cortex-M7 есть D-cache,
 * драйвер STM32 отклоняет буферы вне nocache-региона).
 */
static uint8_t __nocache dma_rx[NPORTS][2][DMA_CHUNK];
static uint8_t __nocache dma_tx[NPORTS][DMA_CHUNK];

/* --- Состояние порта ----------------------------------------------------- */

struct port {
	const struct device *dev;
	int idx;
	bool dma;
	volatile bool open;
	struct line_cfg cfg;

	struct k_spinlock lock;   /* защищает кольца, статистику, line_state */
	struct ring_buf rx_rb;
	struct ring_buf tx_rb;
	uint8_t rx_mem[RING_SIZE];
	uint8_t tx_mem[RING_SIZE];

	atomic_t tx_busy;         /* DMA: идёт передача из dma_tx */
	uint8_t next_rx;          /* DMA: какой из двух RX-буферов отдать следующим */
	struct k_work_delayable rx_restart;

	uint8_t line_state;
	struct port_stats st;

	uart_port_notify_t cb;
	void *cb_data;
};

/* Кольца RX/TX (7 × 2 × 4 КБ) живут в DTCM (W0.5): ноль-вейт для CPU,
 * секция .dtcm_bss обнуляется на старте. DMA-буферы не в DTCM. */
static struct port ports[NPORTS] __dtcm_bss_section;

/* Порт по индексу или NULL, если индекс вне 0..NPORTS-1 */
static struct port *get_port(int idx)
{
	if (idx < 0 || idx >= (int)NPORTS) {
		return NULL;
	}
	return &ports[idx];
}

static  void notify(struct port *p)
{
	uart_port_notify_t cb = p->cb;

	if (cb != NULL) {
		cb(p->idx, p->cb_data);
	}
}

static void note_errors(struct port *p, int err)
{
	if (err <= 0) {
		return;
	}

	k_spinlock_key_t key = k_spin_lock(&p->lock);

	if (err & UART_ERROR_OVERRUN) {
		p->st.overrun++;
		p->line_state |= LS_OVERRUN;
	}
	if (err & UART_ERROR_PARITY) {
		p->st.parity_err++;
		p->line_state |= LS_PARITY;
	}
	if (err & UART_ERROR_FRAMING) {
		p->st.framing_err++;
		p->line_state |= LS_FRAMING;
	}
	if (err & UART_BREAK) {
		p->st.breaks++;
		p->line_state |= LS_BREAK;
	}

	k_spin_unlock(&p->lock, key);
	notify(p);
}

static void rx_store(struct port *p, const uint8_t *data, size_t len)
{
	k_spinlock_key_t key = k_spin_lock(&p->lock);
	uint32_t put = ring_buf_put(&p->rx_rb, data, len);

	p->st.rx_bytes += len;
	if (put < len) {
		p->st.rx_dropped += len - put;
	}
	k_spin_unlock(&p->lock, key);

	notify(p);
}

static int to_uart_config(const struct line_cfg *lc, struct uart_config *uc)
{
	if (lc->baud < 300 || lc->baud > 6000000) {
		return -EINVAL;
	}
	uc->baudrate = lc->baud;

	switch (lc->data_bits) {
	case 7:
		uc->data_bits = UART_CFG_DATA_BITS_7;
		break;
	case 8:
		uc->data_bits = UART_CFG_DATA_BITS_8;
		break;
	default:
		return -EINVAL;
	}

	switch (lc->parity) {
	case LC_PARITY_NONE:
		uc->parity = UART_CFG_PARITY_NONE;
		break;
	case LC_PARITY_ODD:
		uc->parity = UART_CFG_PARITY_ODD;
		break;
	case LC_PARITY_EVEN:
		uc->parity = UART_CFG_PARITY_EVEN;
		break;
	default:
		return -EINVAL;
	}

	switch (lc->stop_bits) {
	case LC_STOP_1:
		uc->stop_bits = UART_CFG_STOP_BITS_1;
		break;
	case LC_STOP_1_5:
		uc->stop_bits = UART_CFG_STOP_BITS_1_5;
		break;
	case LC_STOP_2:
		uc->stop_bits = UART_CFG_STOP_BITS_2;
		break;
	default:
		return -EINVAL;
	}

	if (lc->flow != LC_FLOW_NONE && lc->flow != LC_FLOW_XONXOFF) {
		return -EINVAL;
	}
	/* Аппаратных RTS/CTS нет: XON/XOFF делается программно выше по стеку */
	uc->flow_ctrl = UART_CFG_FLOW_CTRL_NONE;

	return 0;
}

/* --- Бэкенд DMA (async API) ---------------------------------------------- */

static int dma_rx_start(struct port *p)
{
	p->next_rx = 1;
	return uart_rx_enable(p->dev, dma_rx[p->idx][0], DMA_CHUNK, RX_TIMEOUT_US);
}

static void dma_tx_kick(struct port *p)
{
	for (;;) {
		if (!atomic_cas(&p->tx_busy, 0, 1)) {
			return; /* передача уже идёт, TX_DONE заберёт остальное */
		}

		k_spinlock_key_t key = k_spin_lock(&p->lock);
		uint32_t n = ring_buf_get(&p->tx_rb, dma_tx[p->idx], DMA_CHUNK);

		k_spin_unlock(&p->lock, key);

		if (n > 0) {
			int err = uart_tx(p->dev, dma_tx[p->idx], n, SYS_FOREVER_US);

			if (err != 0) {
				LOG_ERR("port %d: uart_tx failed (%d), %u bytes lost",
					p->idx + 1, err, n);
				atomic_set(&p->tx_busy, 0);
			}
			return;
		}

		atomic_set(&p->tx_busy, 0);

		/* Между ring_buf_get() и сбросом флага могли дописать данные */
		key = k_spin_lock(&p->lock);
		bool empty = ring_buf_is_empty(&p->tx_rb);

		k_spin_unlock(&p->lock, key);
		if (empty) {
			return;
		}
	}
}

static void dma_cb(const struct device *dev, struct uart_event *evt, void *user_data)
{
	struct port *p = user_data;

	switch (evt->type) {
	case UART_RX_RDY:
		rx_store(p, evt->data.rx.buf + evt->data.rx.offset, evt->data.rx.len);
		break;

	case UART_RX_BUF_REQUEST:
		uart_rx_buf_rsp(dev, dma_rx[p->idx][p->next_rx], DMA_CHUNK);
		p->next_rx ^= 1;
		break;

	case UART_RX_BUF_RELEASED:
		break;

	case UART_RX_STOPPED:
		note_errors(p, evt->data.rx_stop.reason);
		break;

	case UART_RX_DISABLED:
		if (p->open) {
			/* Приём остановился (ошибка линии и т.п.): перезапускаем */
			k_work_reschedule(&p->rx_restart, K_MSEC(1));
		}
		break;

	case UART_TX_DONE:
	case UART_TX_ABORTED: {
		k_spinlock_key_t key = k_spin_lock(&p->lock);

		p->st.tx_bytes += evt->data.tx.len;
		k_spin_unlock(&p->lock, key);

		atomic_set(&p->tx_busy, 0);
		if (p->open) {
			dma_tx_kick(p);
		}
		notify(p);
		break;
	}

	default:
		break;
	}
}

static void rx_restart_handler(struct k_work *work)
{
	struct k_work_delayable *dw = k_work_delayable_from_work(work);
	struct port *p = CONTAINER_OF(dw, struct port, rx_restart);

	if (!p->open) {
		return;
	}

	int err = dma_rx_start(p);

	if (err != 0 && err != -EBUSY) {
		LOG_ERR("port %d: RX restart failed (%d)", p->idx + 1, err);
	}
}

/* --- Бэкенд на прерываниях ----------------------------------------------- */

static void irq_cb(const struct device *dev, void *user_data)
{
	struct port *p = user_data;

	uart_irq_update(dev);

	note_errors(p, uart_err_check(dev));

	if (uart_irq_rx_ready(dev)) {
		uint8_t buf[32];
		int n;

		while ((n = uart_fifo_read(dev, buf, sizeof(buf))) > 0) {
			rx_store(p, buf, n);
		}
	}

	if (uart_irq_tx_ready(dev)) {
		uint8_t *data;
		int sent = 0;
		k_spinlock_key_t key = k_spin_lock(&p->lock);
		uint32_t avail = MIN(ring_buf_get_ptr(&p->tx_rb, &data, 0), 16U);

		if (avail == 0) {
			/* Выключаем под замком, чтобы не разминуться с uart_port_write() */
			uart_irq_tx_disable(dev);
		} else {
			sent = uart_fifo_fill(dev, data, avail);
			if (sent < 0) {
				sent = 0;
			}
			ring_buf_consume(&p->tx_rb, sent);
			p->st.tx_bytes += sent;
		}
		k_spin_unlock(&p->lock, key);

		if (sent > 0) {
			notify(p);
		}
	}
}

/* --- Публичный API ------------------------------------------------------- */

int uart_port_count(void)
{
	return NPORTS;
}

const char *uart_port_name(int idx)
{
	if (get_port(idx) == NULL) {
		return "?";
	}
	return port_labels[idx][0] != NULL ? port_labels[idx][0] : port_devs[idx]->name;
}

bool uart_port_is_dma(int idx)
{
	struct port *p = get_port(idx);

	if (p == NULL) {
		return false;
	}
	return p->dma;
}

bool uart_port_is_open(int idx)
{
	struct port *p = get_port(idx);

	if (p == NULL) {
		return false;
	}
	return p->open;
}

int uart_port_open(int idx, const struct line_cfg *cfg,
		   uart_port_notify_t cb, void *user_data)
{
	struct port *p = get_port(idx);

	if (p == NULL) {
		return -EINVAL;
	}
	struct uart_config uc;
	int err;

	if (p->open) {
		return -EALREADY;
	}
	if (!device_is_ready(p->dev)) {
		LOG_ERR("port %d: %s is not ready", idx + 1, p->dev->name);
		return -ENODEV;
	}

	err = to_uart_config(cfg, &uc);
	if (err != 0) {
		return err;
	}
	err = uart_configure(p->dev, &uc);
	if (err != 0) {
		LOG_ERR("port %d: uart_configure failed (%d)", idx + 1, err);
		return err;
	}

	p->cfg = *cfg;
	ring_buf_reset(&p->rx_rb);
	ring_buf_reset(&p->tx_rb);
	atomic_set(&p->tx_busy, 0);
	p->line_state = 0;
	p->cb = cb;
	p->cb_data = user_data;
	p->open = true;

	if (p->dma) {
		err = uart_callback_set(p->dev, dma_cb, p);
		if (err == 0) {
			err = dma_rx_start(p);
		}
	} else {
		err = uart_irq_callback_user_data_set(p->dev, irq_cb, p);
		if (err == 0) {
			uart_irq_rx_enable(p->dev);
			uart_irq_err_enable(p->dev);
		}
	}

	if (err != 0) {
		LOG_ERR("port %d: start failed (%d)", idx + 1, err);
		p->open = false;
		p->cb = NULL;
	}

	return err;
}

void uart_port_close(int idx)
{
	struct port *p = get_port(idx);

	if (p == NULL) {
		return;
	}

	if (!p->open) {
		return;
	}
	p->open = false;

	if (p->dma) {
		k_work_cancel_delayable(&p->rx_restart);
		(void)uart_rx_disable(p->dev);
		(void)uart_tx_abort(p->dev);
	} else {
		uart_irq_rx_disable(p->dev);
		uart_irq_tx_disable(p->dev);
		uart_irq_err_disable(p->dev);
	}
	p->cb = NULL;
}

int uart_port_configure(int idx, const struct line_cfg *cfg)
{
	struct port *p = get_port(idx);

	if (p == NULL) {
		return -EINVAL;
	}
	struct uart_config uc;
	int err = to_uart_config(cfg, &uc);

	if (err != 0) {
		return err;
	}

	if (!p->open) {
		err = uart_configure(p->dev, &uc);
		if (err == 0) {
			p->cfg = *cfg;
		}
		return err;
	}

	uart_port_notify_t cb = p->cb;
	void *cb_data = p->cb_data;

	uart_port_close(idx);
	err = uart_port_open(idx, cfg, cb, cb_data);
	if (err != 0) {
		LOG_ERR("port %d: reopen with new config failed (%d)", idx + 1, err);
	}

	return err;
}

int uart_port_get_cfg(int idx, struct line_cfg *cfg)
{
	struct port *p = get_port(idx);

	if (p == NULL) {
		return -EINVAL;
	}
	*cfg = p->cfg;
	return 0;
}

size_t uart_port_write(int idx, const uint8_t *buf, size_t len)
{
	struct port *p = get_port(idx);

	if (p == NULL) {
		return 0;
	}

	if (!p->open || len == 0) {
		return 0;
	}

	k_spinlock_key_t key = k_spin_lock(&p->lock);
	uint32_t n = ring_buf_put(&p->tx_rb, buf, len);

	if (!p->dma && n > 0) {
		uart_irq_tx_enable(p->dev);
	}
	k_spin_unlock(&p->lock, key);

	if (p->dma && n > 0) {
		dma_tx_kick(p);
	}

	return n;
}

size_t uart_port_read(int idx, uint8_t *buf, size_t len)
{
	struct port *p = get_port(idx);

	if (p == NULL) {
		return 0;
	}
	k_spinlock_key_t key = k_spin_lock(&p->lock);
	uint32_t n = ring_buf_get(&p->rx_rb, buf, len);

	k_spin_unlock(&p->lock, key);
	return n;
}

size_t uart_port_rx_avail(int idx)
{
	struct port *p = get_port(idx);

	if (p == NULL) {
		return 0;
	}
	k_spinlock_key_t key = k_spin_lock(&p->lock);
	uint32_t n = ring_buf_size_get(&p->rx_rb);

	k_spin_unlock(&p->lock, key);
	return n;
}

size_t uart_port_tx_space(int idx)
{
	struct port *p = get_port(idx);

	if (p == NULL) {
		return 0;
	}
	k_spinlock_key_t key = k_spin_lock(&p->lock);
	uint32_t n = ring_buf_space_get(&p->tx_rb);

	k_spin_unlock(&p->lock, key);
	return n;
}

bool uart_port_tx_idle(int idx)
{
	struct port *p = get_port(idx);

	if (p == NULL) {
		return true;
	}
	k_spinlock_key_t key = k_spin_lock(&p->lock);
	bool empty = ring_buf_is_empty(&p->tx_rb);

	k_spin_unlock(&p->lock, key);
	return empty && atomic_get(&p->tx_busy) == 0;
}

int uart_port_set_break(int idx, bool on)
{
	if (get_port(idx) == NULL) {
		return -EINVAL;
	}

	/*
	 * Ограничение: аппаратный break STM32 (SBKRQ) длится ровно один кадр,
	 * поэтому "break on" шлёт один короткий break, а "break off" ничего не
	 * делает. Длинный break (TX -> GPIO с уровнем 0 через pinctrl) на будущее.
	 */
	if (on) {
		LL_USART_RequestBreakSending((USART_TypeDef *)port_regs[idx]);
	}
	return 0;
}

uint8_t uart_port_line_state(int idx)
{
	struct port *p = get_port(idx);

	if (p == NULL) {
		return 0;
	}
	k_spinlock_key_t key = k_spin_lock(&p->lock);
	uint8_t ls = p->line_state;

	p->line_state = 0;
	k_spin_unlock(&p->lock, key);
	return ls;
}

void uart_port_purge(int idx, bool rx, bool tx)
{
	struct port *p = get_port(idx);

	if (p == NULL) {
		return;
	}
	k_spinlock_key_t key = k_spin_lock(&p->lock);

	if (rx) {
		ring_buf_reset(&p->rx_rb);
	}
	if (tx) {
		ring_buf_reset(&p->tx_rb);
	}
	k_spin_unlock(&p->lock, key);
}

void uart_port_stats(int idx, struct port_stats *out, bool reset)
{
	struct port *p = get_port(idx);

	if (p == NULL) {
		return;
	}
	k_spinlock_key_t key = k_spin_lock(&p->lock);

	if (out != NULL) {
		*out = p->st;
	}
	if (reset) {
		memset(&p->st, 0, sizeof(p->st));
	}
	k_spin_unlock(&p->lock, key);
}

/* --- Формат линии "8N1" -------------------------------------------------- */

int line_cfg_parse_format(const char *s, struct line_cfg *cfg)
{
	if (s == NULL || strlen(s) < 3) {
		return -EINVAL;
	}

	uint8_t data_bits;
	uint8_t parity;
	uint8_t stop;

	switch (s[0]) {
	case '7':
		data_bits = 7;
		break;
	case '8':
		data_bits = 8;
		break;
	default:
		return -EINVAL;
	}

	switch (s[1]) {
	case 'N':
	case 'n':
		parity = LC_PARITY_NONE;
		break;
	case 'O':
	case 'o':
		parity = LC_PARITY_ODD;
		break;
	case 'E':
	case 'e':
		parity = LC_PARITY_EVEN;
		break;
	default:
		return -EINVAL;
	}

	if (strcmp(&s[2], "1") == 0) {
		stop = LC_STOP_1;
	} else if (strcmp(&s[2], "1.5") == 0) {
		stop = LC_STOP_1_5;
	} else if (strcmp(&s[2], "2") == 0) {
		stop = LC_STOP_2;
	} else {
		return -EINVAL;
	}

	cfg->data_bits = data_bits;
	cfg->parity = parity;
	cfg->stop_bits = stop;
	return 0;
}

void line_cfg_format(const struct line_cfg *cfg, char *buf, size_t n)
{
	static const char par[] = {'N', 'O', 'E'};
	static const char *const stop[] = {"1", "1.5", "2"};

	snprintf(buf, n, "%u%c%s",
		 cfg->data_bits,
		 cfg->parity < ARRAY_SIZE(par) ? par[cfg->parity] : '?',
		 cfg->stop_bits < ARRAY_SIZE(stop) ? stop[cfg->stop_bits] : "?");
}

/* --- Инициализация ------------------------------------------------------- */

static int uart_port_sys_init(void)
{
	for (size_t i = 0; i < NPORTS; i++) {
		struct port *p = &ports[i];

		p->dev = port_devs[i];
		p->idx = i;
		p->dma = port_has_dma[i];
		ring_buf_init(&p->rx_rb, sizeof(p->rx_mem), p->rx_mem);
		ring_buf_init(&p->tx_rb, sizeof(p->tx_mem), p->tx_mem);
		k_work_init_delayable(&p->rx_restart, rx_restart_handler);
	}

	return 0;
}

SYS_INIT(uart_port_sys_init, APPLICATION, 0);
