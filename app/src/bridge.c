/*
 * bridge: мост UART <-> TCP, raw TCP без RFC2217.
 *
 * На каждый порт свой поток. Поток держит слушающий сокет 0.0.0.0:4001+idx
 * и не больше одного клиента. Работает только через zsock_* и uart_port_*.
 *
 * Пробуждение по данным UART пока опросом: zsock_poll с таймаутом 2 мс, если
 * в RX-кольце есть данные, иначе 20 мс (notify uart_port зовётся из ISR).
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdio.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/socket.h>

#include "bridge.h"
#include "uart_port.h"

LOG_MODULE_REGISTER(bridge, LOG_LEVEL_INF);

#define BRIDGE_BASE_PORT  4001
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

struct bridge_port {
	int idx;
	int listen_fd;
	int client_fd;
	int64_t pending_since; /* когда появился первый непосланный байт, 0 = нет */
	atomic_t paused;       /* bridge_pause(): не трогаем RX/TX порта */
	char peer[NET_INET_ADDRSTRLEN + 6];
	uint8_t buf[CHUNK];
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

static void set_peer(struct bridge_port *bp, const char *s)
{
	k_mutex_lock(&peer_lock, K_FOREVER);
	snprintf(bp->peer, sizeof(bp->peer), "%s", s);
	k_mutex_unlock(&peer_lock);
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
	set_peer(bp, "");
}

static int listen_open(struct bridge_port *bp)
{
	struct net_sockaddr_in addr = {
		.sin_family = NET_AF_INET,
		.sin_port = net_htons(bridge_tcp_port(bp->idx)),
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

	bp->listen_fd = fd;
	return 0;
}

static void client_accept(struct bridge_port *bp)
{
	struct net_sockaddr_in addr;
	net_socklen_t len = sizeof(addr);
	int fd = zsock_accept(bp->listen_fd, (struct net_sockaddr *)&addr, &len);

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

	char ip[NET_INET_ADDRSTRLEN];
	char peer[sizeof(bp->peer)];

	if (zsock_inet_ntop(NET_AF_INET, &addr.sin_addr, ip, sizeof(ip)) == NULL) {
		snprintf(ip, sizeof(ip), "?");
	}
	snprintf(peer, sizeof(peer), "%s:%u", ip, net_ntohs(addr.sin_port));

	bp->client_fd = fd;
	bp->pending_since = 0;
	set_peer(bp, peer);
	LOG_INF("port %d: %s connected", bp->idx + 1, peer);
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
		if (!send_all(bp, bp->buf, avail)) {
			client_close(bp, "send failed, closed");
			return;
		}
		if (avail < sizeof(bp->buf)) {
			break;
		}
	}
	bp->pending_since = 0;
}

/* Сеть -> UART; вызывается, только если в TX-кольце есть место */
static void net_to_uart(struct bridge_port *bp)
{
	size_t space = MIN(uart_port_tx_space(bp->idx), sizeof(bp->buf));
	ssize_t n = zsock_recv(bp->client_fd, bp->buf, space, ZSOCK_MSG_DONTWAIT);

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

	size_t put = uart_port_write(bp->idx, bp->buf, n);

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

	while (listen_open(bp) != 0) {
		LOG_ERR("port %d: cannot listen on TCP %u, retry in 1 s",
			bp->idx + 1, bridge_tcp_port(bp->idx));
		k_sleep(K_SECONDS(1));
	}
	LOG_DBG("port %d: listening on TCP %u", bp->idx + 1, bridge_tcp_port(bp->idx));

	for (;;) {
		struct zsock_pollfd fds[2] = {
			{ .fd = bp->listen_fd, .events = ZSOCK_POLLIN },
			{ .fd = -1 },
		};
		int nfds = 1;
		bool paused = atomic_get(&bp->paused) != 0;
		bool rx_pending = !paused && uart_port_rx_avail(bp->idx) > 0;

		if (bp->client_fd >= 0) {
			fds[1].fd = bp->client_fd;
			/* Обратное давление: не читаем из сети, пока UART не освободит место */
			fds[1].events = !paused && uart_port_tx_space(bp->idx) > 0 ?
					ZSOCK_POLLIN : 0;
			nfds = 2;
		}

		int ret = zsock_poll(fds, nfds, rx_pending ? POLL_BUSY_MS : POLL_IDLE_MS);

		if (ret < 0) {
			LOG_ERR("port %d: poll failed (%d)", bp->idx + 1, -errno);
			k_msleep(POLL_IDLE_MS);
			continue;
		}

		if (fds[0].revents & ZSOCK_POLLIN) {
			client_accept(bp);
		}

		if (nfds == 2 && bp->client_fd == fds[1].fd) {
			if (fds[1].revents & (ZSOCK_POLLERR | ZSOCK_POLLNVAL)) {
				client_close(bp, "socket error, closed");
			} else if (!paused &&
				   (fds[1].revents & (ZSOCK_POLLIN | ZSOCK_POLLHUP))) {
				net_to_uart(bp);
			}
		}

		if (bp->client_fd >= 0 && !uart_port_is_open(bp->idx)) {
			client_close(bp, "UART closed, dropped");
		}

		if (paused) {
			/* POLLHUP приходит сразу: не крутимся вхолостую и не душим shell */
			k_msleep(POLL_BUSY_MS);
			continue;
		}

		if (bp->client_fd >= 0) {
			uart_to_net(bp);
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
		bp->listen_fd = -1;
		bp->client_fd = -1;
		bp->peer[0] = '\0';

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
