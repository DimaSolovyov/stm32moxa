/*
 * bridge: мост UART <-> TCP. Два режима на каждый порт:
 *   - raw TCP:  0.0.0.0:4001+idx, байты как есть;
 *   - RFC2217:  0.0.0.0:5001+idx, Telnet + COM-PORT-OPTION (rfc2217.c).
 * Клиент на порт один на оба слушателя: новый вытесняет старого.
 *
 * На каждый порт свой поток. Работает только через zsock_* и uart_port_*.
 * Пробуждение по данным UART пока опросом: zsock_poll с таймаутом 2 мс, если
 * в RX-кольце есть данные, иначе 20 мс (notify uart_port зовётся из ISR).
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/socket.h>

#include "bridge.h"
#include "config.h"
#include "mon.h"
#include "rfc2217.h"
#include "uart_port.h"

LOG_MODULE_REGISTER(bridge, LOG_LEVEL_INF);

BUILD_ASSERT(LS_OVERRUN == RFC2217_LS_OVERRUN && LS_PARITY == RFC2217_LS_PARITY &&
	     LS_FRAMING == RFC2217_LS_FRAMING && LS_BREAK == RFC2217_LS_BREAK,
	     "LS_* in uart_port.h and rfc2217.h differ");

#define BRIDGE_BASE_PORT  4001
#define RFC2217_BASE_PORT 5001
#define BRIDGE_MAX_PORTS  8
#define BRIDGE_STACK_SIZE 2048
#define BRIDGE_PRIO       K_PRIO_PREEMPT(8)

#define CHUNK            512  /* максимум за один read/send/recv */
#define PACK_DELAY_MS    5    /* сколько копить мелкие куски из UART */
#define POLL_BUSY_MS     2    /* в RX-кольце есть данные */
#define POLL_IDLE_MS     20

#define KEEPIDLE_S  60
#define KEEPINTVL_S 10
#define KEEPCNT     3

enum bridge_mode {
	MODE_RAW = 0,
	MODE_RFC2217,
	MODE_COUNT,
};

struct bridge_port {
	int idx;
	int listen_fd[MODE_COUNT];
	int client_fd;
	enum bridge_mode mode;
	bool send_failed;      /* net_send из rfc2217 не смог отправить */
	bool suspended;        /* FLOWCONTROL-SUSPEND: не читаем RX-кольцо */
	int64_t pending_since; /* когда появился первый непосланный байт, 0 = нет */
	atomic_t paused;       /* bridge_pause(): не трогаем RX/TX порта */
	atomic_t kick;         /* bridge_client_kick(): поток закроет клиента */
	struct rfc2217 rfc;
	char peer[NET_INET_ADDRSTRLEN + 12];
	/* Данные о клиенте под peer_lock: для shell и веба (W2) */
	uint8_t peer_ip[4];
	uint16_t peer_port;
	enum bridge_client_mode peer_mode;
	uint8_t buf[CHUNK];
	/* Сеть -> UART в режиме RFC2217: недоразобранный остаток recv */
	uint8_t in_buf[CHUNK];
	size_t in_len;
	size_t in_off;
	/* UART -> сеть в режиме RFC2217: 0xFF удваиваются */
	uint8_t esc[2 * CHUNK];
};

static struct bridge_port bports[BRIDGE_MAX_PORTS];
static struct k_thread threads[BRIDGE_MAX_PORTS];
static K_THREAD_STACK_ARRAY_DEFINE(stacks, BRIDGE_MAX_PORTS, BRIDGE_STACK_SIZE);
static K_MUTEX_DEFINE(peer_lock);

static int nports(void)
{
	return MIN(uart_port_count(), BRIDGE_MAX_PORTS);
}

uint16_t bridge_tcp_port(int idx)
{
	return BRIDGE_BASE_PORT + idx;
}

uint16_t bridge_rfc2217_port(int idx)
{
	return RFC2217_BASE_PORT + idx;
}

static uint16_t listen_port(int idx, enum bridge_mode mode)
{
	return mode == MODE_RFC2217 ? bridge_rfc2217_port(idx) : bridge_tcp_port(idx);
}

int bridge_client_str(int idx, char *buf, size_t n)
{
	if (idx < 0 || idx >= nports() || n == 0) {
		return -EINVAL;
	}

	k_mutex_lock(&peer_lock, K_FOREVER);
	snprintf(buf, n, "%s", bports[idx].peer[0] != '\0' ? bports[idx].peer : "-");
	k_mutex_unlock(&peer_lock);
	return 0;
}

void bridge_pause(int idx, bool on)
{
	if (idx < 0 || idx >= nports()) {
		return;
	}
	atomic_set(&bports[idx].paused, on ? 1 : 0);
	if (!on) {
		bports[idx].pending_since = 0;
	}
}

int bridge_client_kick(int idx)
{
	if (idx < 0 || idx >= nports()) {
		return -EINVAL;
	}
	atomic_set(&bports[idx].kick, 1);
	return 0;
}

int bridge_client_info(int idx, uint8_t ip[4], uint16_t *port,
		       enum bridge_client_mode *mode)
{
	if (idx < 0 || idx >= nports()) {
		return -EINVAL;
	}

	k_mutex_lock(&peer_lock, K_FOREVER);
	if (bports[idx].peer_mode == BRIDGE_CLIENT_NONE) {
		k_mutex_unlock(&peer_lock);
		return -ENOTCONN;
	}
	if (ip != NULL) {
		memcpy(ip, bports[idx].peer_ip, 4);
	}
	if (port != NULL) {
		*port = bports[idx].peer_port;
	}
	if (mode != NULL) {
		*mode = bports[idx].peer_mode;
	}
	k_mutex_unlock(&peer_lock);
	return 0;
}

static void client_close(struct bridge_port *bp, const char *why)
{
	if (bp->client_fd < 0) {
		return;
	}
	LOG_INF("port %d: %s %s", bp->idx + 1, bp->peer, why);
	zsock_close(bp->client_fd);
	bp->client_fd = -1;
	bp->pending_since = 0;
	bp->in_len = 0;
	bp->in_off = 0;
	bp->suspended = false;
	if (bp->mode == MODE_RFC2217 && uart_port_is_open(bp->idx)) {
		struct config_port saved;
		struct line_cfg cur;
		int err = config_port_load(bp->idx + 1, &saved);

		uart_port_get_cfg(bp->idx, &cur);
		/* 0 — запись во flash, -ENOENT — заводские значения */
		if ((err == 0 || err == -ENOENT) && line_cfg_diff(&saved.cfg, &cur)) {
			(void)uart_port_configure(bp->idx, &saved.cfg);
		}
	}

	k_mutex_lock(&peer_lock, K_FOREVER);
	bp->peer[0] = '\0';
	bp->peer_ip[0] = bp->peer_ip[1] = bp->peer_ip[2] = bp->peer_ip[3] = 0;
	bp->peer_port = 0;
	bp->peer_mode = BRIDGE_CLIENT_NONE;
	k_mutex_unlock(&peer_lock);
}

static int listen_open(int idx, enum bridge_mode mode)
{
	struct net_sockaddr_in addr = {
		.sin_family = NET_AF_INET,
		.sin_port = net_htons(listen_port(idx, mode)),
		.sin_addr.s_addr = NET_INADDR_ANY,
	};
	int one = 1;
	int fd = zsock_socket(NET_AF_INET, NET_SOCK_STREAM, NET_IPPROTO_TCP);

	if (fd < 0) {
		return -errno;
	}

	(void)zsock_setsockopt(fd, ZSOCK_SOL_SOCKET, ZSOCK_SO_REUSEADDR, &one, sizeof(one));

	if (zsock_bind(fd, (struct net_sockaddr *)&addr, sizeof(addr)) < 0 ||
	    zsock_listen(fd, 1) < 0) {
		int err = -errno;

		zsock_close(fd);
		return err;
	}

	return fd;
}

/* Отправить всё; false = клиента надо закрыть */
static bool send_all(struct bridge_port *bp, const uint8_t *data, size_t len)
{
	while (len > 0) {
		ssize_t n = zsock_send(bp->client_fd, data, len, ZSOCK_MSG_DONTWAIT);

		if (n < 0) {
			if (errno != EAGAIN && errno != EWOULDBLOCK) {
				return false;
			}

			/* Окно TCP заполнено: ждём, пока освободится */
			struct zsock_pollfd pfd = {
				.fd = bp->client_fd,
				.events = ZSOCK_POLLOUT,
			};

			if (zsock_poll(&pfd, 1, 1000) <= 0 ||
			    (pfd.revents & (ZSOCK_POLLERR | ZSOCK_POLLHUP))) {
				return false;
			}
			continue;
		}
		data += n;
		len -= n;
	}
	return true;
}

/* --- Колбэки rfc2217 ----------------------------------------------------- */

static void rfc_net_send(void *ud, const uint8_t *b, size_t n)
{
	struct bridge_port *bp = ud;

	if (!bp->send_failed && !send_all(bp, b, n)) {
		bp->send_failed = true;
	}
}

static size_t rfc_uart_write(void *ud, const uint8_t *b, size_t n)
{
	struct bridge_port *bp = ud;
	size_t put = uart_port_write(bp->idx, b, n);

	/* W4: отвод TX-байтов в веб-монитор */
	if (put > 0) {
		web_mon_tap(bp->idx, true, b, put);
	}
	return put;
}

static int rfc_set_baud(void *ud, uint32_t baud)
{
	struct bridge_port *bp = ud;
	struct line_cfg cfg;

	uart_port_get_cfg(bp->idx, &cfg);
	cfg.baud = baud;
	return uart_port_configure(bp->idx, &cfg);
}

static int rfc_set_format(void *ud, uint8_t datasize, uint8_t parity_rfc, uint8_t stop_rfc)
{
	struct bridge_port *bp = ud;
	struct line_cfg cfg;

	uart_port_get_cfg(bp->idx, &cfg);
	cfg.data_bits = datasize;

	switch (parity_rfc) {
	case RFC_PARITY_ODD:
		cfg.parity = LC_PARITY_ODD;
		break;
	case RFC_PARITY_EVEN:
		cfg.parity = LC_PARITY_EVEN;
		break;
	default:
		cfg.parity = LC_PARITY_NONE;
		break;
	}

	switch (stop_rfc) {
	case RFC_STOP_2:
		cfg.stop_bits = LC_STOP_2;
		break;
	case RFC_STOP_1_5:
		cfg.stop_bits = LC_STOP_1_5;
		break;
	default:
		cfg.stop_bits = LC_STOP_1;
		break;
	}

	return uart_port_configure(bp->idx, &cfg);
}

static void rfc_get_cfg(void *ud, uint32_t *baud, uint8_t *datasize, uint8_t *parity_rfc,
			uint8_t *stop_rfc)
{
	struct bridge_port *bp = ud;
	struct line_cfg cfg;

	uart_port_get_cfg(bp->idx, &cfg);
	*baud = cfg.baud;
	*datasize = cfg.data_bits;
	*parity_rfc = cfg.parity == LC_PARITY_ODD  ? RFC_PARITY_ODD :
		      cfg.parity == LC_PARITY_EVEN ? RFC_PARITY_EVEN : RFC_PARITY_NONE;
	*stop_rfc = cfg.stop_bits == LC_STOP_2   ? RFC_STOP_2 :
		    cfg.stop_bits == LC_STOP_1_5 ? RFC_STOP_1_5 : RFC_STOP_1;
}

static void rfc_purge(void *ud, bool rx, bool tx)
{
	struct bridge_port *bp = ud;

	uart_port_purge(bp->idx, rx, tx);
	if (rx) {
		bp->pending_since = 0;
	}
}

static int rfc_set_break(void *ud, bool on)
{
	struct bridge_port *bp = ud;

	return uart_port_set_break(bp->idx, on);
}

static void rfc_suspend(void *ud, bool on)
{
	struct bridge_port *bp = ud;

	bp->suspended = on;
}

static const struct rfc2217_ops rfc_ops = {
	.net_send = rfc_net_send,
	.uart_write = rfc_uart_write,
	.set_baud = rfc_set_baud,
	.set_format = rfc_set_format,
	.get_cfg = rfc_get_cfg,
	.purge = rfc_purge,
	.set_break = rfc_set_break,
	.suspend = rfc_suspend,
};

/* --- Клиент ---------------------------------------------------------------- */

static void client_accept(struct bridge_port *bp, enum bridge_mode mode)
{
	struct net_sockaddr_in addr;
	net_socklen_t len = sizeof(addr);
	int fd = zsock_accept(bp->listen_fd[mode], (struct net_sockaddr *)&addr, &len);

	if (fd < 0) {
		LOG_WRN("port %d: accept failed (%d)", bp->idx + 1, -errno);
		return;
	}

	if (!uart_port_is_open(bp->idx)) {
		LOG_WRN("port %d: UART is not open, rejecting client", bp->idx + 1);
		zsock_close(fd);
		return;
	}

	/* Новый клиент вытесняет старого, как в NPort */
	client_close(bp, "replaced by new client");

	int one = 1;
	int idle = KEEPIDLE_S;
	int intvl = KEEPINTVL_S;
	int cnt = KEEPCNT;

	(void)zsock_setsockopt(fd, NET_IPPROTO_TCP, ZSOCK_TCP_NODELAY, &one, sizeof(one));
	(void)zsock_setsockopt(fd, ZSOCK_SOL_SOCKET, ZSOCK_SO_KEEPALIVE, &one, sizeof(one));
	(void)zsock_setsockopt(fd, NET_IPPROTO_TCP, ZSOCK_TCP_KEEPIDLE, &idle, sizeof(idle));
	(void)zsock_setsockopt(fd, NET_IPPROTO_TCP, ZSOCK_TCP_KEEPINTVL, &intvl, sizeof(intvl));
	(void)zsock_setsockopt(fd, NET_IPPROTO_TCP, ZSOCK_TCP_KEEPCNT, &cnt, sizeof(cnt));

	uart_port_purge(bp->idx, true, true);
	(void)uart_port_line_state(bp->idx); /* старые ошибки линии новому клиенту не нужны */

	char ip[NET_INET_ADDRSTRLEN];
	char peer[sizeof(bp->peer)];

	if (zsock_inet_ntop(NET_AF_INET, &addr.sin_addr, ip, sizeof(ip)) == NULL) {
		snprintf(ip, sizeof(ip), "?");
	}
	snprintf(peer, sizeof(peer), "%s:%u %s", ip, net_ntohs(addr.sin_port),
		 mode == MODE_RFC2217 ? "rfc" : "raw");

	bp->client_fd = fd;
	bp->mode = mode;
	bp->send_failed = false;
	bp->suspended = false;
	bp->pending_since = 0;
	bp->in_len = 0;
	bp->in_off = 0;
	k_mutex_lock(&peer_lock, K_FOREVER);
	snprintf(bp->peer, sizeof(bp->peer), "%s", peer);
	memcpy(bp->peer_ip, addr.sin_addr.s4_addr, 4);
	bp->peer_port = net_ntohs(addr.sin_port);
	bp->peer_mode = (mode == MODE_RFC2217) ? BRIDGE_CLIENT_RFC : BRIDGE_CLIENT_RAW;
	k_mutex_unlock(&peer_lock);
	LOG_INF("port %d: %s connected", bp->idx + 1, peer);

	if (mode == MODE_RFC2217) {
		rfc2217_init(&bp->rfc, &rfc_ops, bp, bp->idx);
		rfc2217_start(&bp->rfc);
		if (bp->send_failed) {
			client_close(bp, "send failed, closed");
		}
	}
}

/* UART -> сеть, с упаковкой мелких кусков */
static void uart_to_net(struct bridge_port *bp)
{
	size_t avail = uart_port_rx_avail(bp->idx);

	if (avail == 0) {
		bp->pending_since = 0;
		return;
	}

	int64_t now = k_uptime_get();

	if (bp->pending_since == 0) {
		bp->pending_since = now;
	}
	if (avail < CHUNK && now - bp->pending_since < PACK_DELAY_MS) {
		return;
	}

	while ((avail = uart_port_read(bp->idx, bp->buf, sizeof(bp->buf))) > 0) {
		/* W4: отвод RX-байтов в веб-монитор (сырые, до rfc-escape) */
		web_mon_tap(bp->idx, false, bp->buf, avail);
		const uint8_t *out = bp->buf;
		size_t out_len = avail;

		if (bp->mode == MODE_RFC2217) {
			/* esc вдвое больше buf: влезает всё */
			out_len = rfc2217_escape(bp->buf, avail, bp->esc, sizeof(bp->esc), NULL);
			out = bp->esc;
		}
		if (!send_all(bp, out, out_len)) {
			client_close(bp, "send failed, closed");
			return;
		}
		if (avail < sizeof(bp->buf)) {
			break;
		}
	}
	bp->pending_since = 0;
}

/* RFC2217: разобрать остаток in_buf, сколько примет UART */
static void rfc_drain(struct bridge_port *bp)
{
	if (bp->in_off >= bp->in_len) {
		return;
	}

	bp->in_off += rfc2217_input(&bp->rfc, bp->in_buf + bp->in_off, bp->in_len - bp->in_off);
	if (bp->in_off >= bp->in_len) {
		bp->in_len = 0;
		bp->in_off = 0;
	}
	if (bp->send_failed) {
		client_close(bp, "send failed, closed");
	}
}

/* Сеть -> UART; вызывается, только если в TX-кольце есть место */
static void net_to_uart(struct bridge_port *bp)
{
	bool rfc = bp->mode == MODE_RFC2217;
	uint8_t *dst = rfc ? bp->in_buf : bp->buf;
	size_t space = rfc ? sizeof(bp->in_buf) :
			     MIN(uart_port_tx_space(bp->idx), sizeof(bp->buf));
	ssize_t n = zsock_recv(bp->client_fd, dst, space, ZSOCK_MSG_DONTWAIT);

	if (n == 0) {
		client_close(bp, "disconnected");
		return;
	}
	if (n < 0) {
		if (errno != EAGAIN && errno != EWOULDBLOCK) {
			client_close(bp, "recv failed, disconnected");
		}
		return;
	}

	if (rfc) {
		bp->in_len = n;
		bp->in_off = 0;
		rfc_drain(bp);
		return;
	}

	size_t put = uart_port_write(bp->idx, bp->buf, n);

	/* W4: отвод TX-байтов в веб-монитор */
	if (put > 0) {
		web_mon_tap(bp->idx, true, bp->buf, put);
	}
	if (put < (size_t)n) {
		/* Не должно случаться: recv ограничен свободным местом */
		LOG_WRN("port %d: %u bytes lost to UART", bp->idx + 1,
			(unsigned)(n - put));
	}
}

static void bridge_thread(void *a, void *b, void *c)
{
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	struct bridge_port *bp = a;

	for (int m = 0; m < MODE_COUNT; m++) {
		int fd;

		while ((fd = listen_open(bp->idx, m)) < 0) {
			LOG_ERR("port %d: cannot listen on TCP %u (%d), retry in 1 s",
				bp->idx + 1, listen_port(bp->idx, m), fd);
			k_sleep(K_SECONDS(1));
		}
		bp->listen_fd[m] = fd;
	}
	LOG_DBG("port %d: listening on TCP %u and %u", bp->idx + 1,
		bridge_tcp_port(bp->idx), bridge_rfc2217_port(bp->idx));

	for (;;) {
		struct zsock_pollfd fds[3] = {
			{ .fd = bp->listen_fd[MODE_RAW], .events = ZSOCK_POLLIN },
			{ .fd = bp->listen_fd[MODE_RFC2217], .events = ZSOCK_POLLIN },
			{ .fd = -1 },
		};
		int nfds = 2;
		bool paused = atomic_get(&bp->paused) != 0;
		bool rx_pending = !paused && !bp->suspended && uart_port_rx_avail(bp->idx) > 0;
		bool tx_room = uart_port_tx_space(bp->idx) > 0;

		/* Остаток RFC2217 ждёт места в UART: досылаем, пока не кончится */
		if (bp->client_fd >= 0 && !paused && bp->in_len > 0 && tx_room) {
			rfc_drain(bp);
		}

		if (bp->client_fd >= 0) {
			fds[2].fd = bp->client_fd;
			/* Обратное давление: не читаем из сети, пока UART не освободит место */
			fds[2].events = !paused && tx_room && bp->in_len == 0 ? ZSOCK_POLLIN : 0;
			nfds = 3;
		}

		int ret = zsock_poll(fds, nfds, rx_pending || bp->in_len > 0 ?
						 POLL_BUSY_MS : POLL_IDLE_MS);

		if (ret < 0) {
			LOG_ERR("port %d: poll failed (%d)", bp->idx + 1, -errno);
			k_msleep(POLL_IDLE_MS);
			continue;
		}

		for (int m = 0; m < MODE_COUNT; m++) {
			if (fds[m].revents & ZSOCK_POLLIN) {
				client_accept(bp, m);
			}
		}

		if (nfds == 3 && bp->client_fd == fds[2].fd) {
			if (fds[2].revents & (ZSOCK_POLLERR | ZSOCK_POLLNVAL)) {
				client_close(bp, "socket error, closed");
			} else if (!paused && bp->in_len == 0 &&
				   (fds[2].revents & (ZSOCK_POLLIN | ZSOCK_POLLHUP))) {
				net_to_uart(bp);
			}
		}

		if (bp->client_fd >= 0 && !uart_port_is_open(bp->idx)) {
			client_close(bp, "UART closed, dropped");
		}

		/* Кик снаружи (shell/web): сокет закрывает сам поток порта */
		if (atomic_cas(&bp->kick, 1, 0) && bp->client_fd >= 0) {
			client_close(bp, "kicked");
		}

		/* line_state читается со сбросом: забираем всегда, чтобы не копилась */
		uint8_t ls = uart_port_line_state(bp->idx);

		if (ls != 0U && bp->client_fd >= 0 && bp->mode == MODE_RFC2217) {
			rfc2217_notify_linestate(&bp->rfc, ls);
			if (bp->send_failed) {
				client_close(bp, "send failed, closed");
			}
		}

		if (paused) {
			/* POLLHUP приходит сразу: не крутимся вхолостую и не душим shell */
			k_msleep(POLL_BUSY_MS);
			continue;
		}

		if (bp->client_fd >= 0) {
			if (!bp->suspended) {
				uart_to_net(bp);
			}
		} else if (rx_pending) {
			/* Нет клиента: старые данные не копим */
			uart_port_purge(bp->idx, true, false);
		}
	}
}

int bridge_init(void)
{
	for (int i = 0; i < nports(); i++) {
		struct bridge_port *bp = &bports[i];
		char name[16];

		bp->idx = i;
		bp->listen_fd[MODE_RAW] = -1;
		bp->listen_fd[MODE_RFC2217] = -1;
		bp->client_fd = -1;
		bp->peer[0] = '\0';
		bp->peer_mode = BRIDGE_CLIENT_NONE;

		k_thread_create(&threads[i], stacks[i], K_THREAD_STACK_SIZEOF(stacks[i]),
				bridge_thread, bp, NULL, NULL, BRIDGE_PRIO, 0, K_NO_WAIT);
		snprintf(name, sizeof(name), "bridge%d", i + 1);
		k_thread_name_set(&threads[i], name);
	}

	if (uart_port_count() > BRIDGE_MAX_PORTS) {
		LOG_WRN("only %d of %d ports bridged", BRIDGE_MAX_PORTS, uart_port_count());
	}
	return 0;
}
