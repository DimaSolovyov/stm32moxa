/*
 * ws.c: WebSocket /ws (W4): живые счётчики (1 Гц) и монитор порта.
 *
 * HTTP-сервер делает рукопожатие RFC 6455 (101 уходит ДО колбэка) и отдаёт
 * сокет через websocket_register(); дальше им владеет поток web_ws:
 *   сервер -> клиент, текст: {"t":"stats","up":...,"p":[[rx,tx,client,err],...]}
 *           (client: 0 нет, 1 raw, 2 rfc; err = overrun+parity+framing)
 *   клиент -> сервер, текст: {"t":"mon","n":N} подписка (N 1-based, 0 — снять),
 *                            {"t":"send","n":N,"b64":"..."} отправить в порт
 *   сервер -> клиент, бинарно: [u8 n][u8 dir 0=RX 1=TX][u32 ms LE][data...]
 *
 * Неавторизованный: 101 уже ушёл, закрыть сокет — всё, что можно сделать
 * (возврат < 0, сервер сам websocket_unregister). Фронт всё равно получает
 * 401 на REST-запросах и уходит на экран входа.
 * Один клиент: новый вытесняет старого (старый сокет закрывается, старая
 * сессия заканчивается по ошибке recv).
 *
 * Стек потока — в DTCM (W0.5), приоритет ниже потоков моста и потока
 * HTTP-сервера.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <string.h>

#include <zephyr/data/json.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/linker/section_tags.h>
#include <zephyr/net/http/server.h>
#include <zephyr/net/websocket.h>
#include <zephyr/sys/base64.h>

#include "bridge.h"
#include "mon.h"
#include "uart_port.h"
#include "web.h"

LOG_MODULE_REGISTER(web_ws, LOG_LEVEL_INF);

#define WS_RX_BUF_LEN      1024 /* websocket_register: буфер разбора сессии */
#define WS_MSG_LEN         512  /* макс. текст-сообщение от клиента */
#define WS_RECV_TIMEOUT_MS 200  /* период круга: счётчики + монитор */
#define WS_STATS_MS        1000
#define WS_STACK_SIZE      4096
/* Ниже моста (K_PRIO_PREEMPT(8)) и потока HTTP-сервера */
#define WS_PRIO            K_PRIO_PREEMPT(10)

#define MON_RING_SIZE      2048
#define WS_SEND_TIMEOUT_MS 1000

/* ------------------------------------------------------------------ */
/* Монитор                                                             */
/* ------------------------------------------------------------------ */

/* Писатели: потоки моста (web_mon_tap); читатель: web_ws. Оба держат
 * mon.lock, читатель не видит разорванной записи. */
struct mon {
	struct ring_buf rb;
	uint8_t mem[MON_RING_SIZE];
	int port;             /* idx порта (0-based), -1 — нет подписки */
	uint32_t dropped;     /* байты, потерянные переполнением, с подписки */
	struct k_spinlock lock;
};
static struct mon mon __dtcm_bss_section;

void web_mon_set(int idx)
{
	k_spinlock_key_t key = k_spin_lock(&mon.lock);

	mon.port = idx;
	mon.dropped = 0;
	ring_buf_reset(&mon.rb);
	k_spin_unlock(&mon.lock, key);
}

void web_mon_tap(int idx, bool tx, const uint8_t *data, size_t len)
{
	uint8_t hdr[MON_REC_LEN];

	if (len == 0 || len > MON_DATA_MAX || idx < 0) {
		return;
	}

	k_spinlock_key_t key = k_spin_lock(&mon.lock);

	if (mon.port != idx) {
		k_spin_unlock(&mon.lock, key);
		return;
	}
	if (ring_buf_space_get(&mon.rb) < MON_REC_LEN + len) {
		mon.dropped += len;
		k_spin_unlock(&mon.lock, key);
		return;
	}

	uint32_t ms = (uint32_t)k_uptime_get();

	/* В кадре n — 1-based, как в API */
	hdr[0] = (uint8_t)(idx + 1);
	hdr[1] = tx ? 1U : 0U;
	hdr[2] = (uint8_t)(ms & 0xFFU);
	hdr[3] = (uint8_t)((ms >> 8) & 0xFFU);
	hdr[4] = (uint8_t)((ms >> 16) & 0xFFU);
	hdr[5] = (uint8_t)((ms >> 24) & 0xFFU);
	hdr[6] = (uint8_t)(len & 0xFFU);
	hdr[7] = (uint8_t)(len >> 8);
	ring_buf_put(&mon.rb, hdr, sizeof(hdr));
	ring_buf_put(&mon.rb, data, len);
	k_spin_unlock(&mon.lock, key);
}

int web_mon_read(uint8_t *buf, size_t len)
{
	uint16_t dlen;

	if (len < MON_REC_LEN + MON_DATA_MAX) {
		return -EINVAL;
	}

	k_spinlock_key_t key = k_spin_lock(&mon.lock);

	if (ring_buf_size_get(&mon.rb) < MON_REC_LEN) {
		k_spin_unlock(&mon.lock, key);
		return 0;
	}
	ring_buf_get(&mon.rb, buf, MON_REC_LEN);
	memcpy(&dlen, buf + 6, sizeof(dlen));
	/* Писатель кладёт заголовок+данные атомарно под локом, dlen влезает */
	size_t got = ring_buf_get(&mon.rb, buf + MON_REC_LEN, dlen);

	k_spin_unlock(&mon.lock, key);
	return got == dlen ? (int)MON_REC_LEN + (int)dlen : 0;
}

uint32_t web_mon_dropped(void)
{
	k_spinlock_key_t key = k_spin_lock(&mon.lock);
	uint32_t d = mon.dropped;

	k_spin_unlock(&mon.lock, key);
	return d;
}

/* ------------------------------------------------------------------ */
/* WebSocket: ресурс /ws + поток web_ws                                */
/* ------------------------------------------------------------------ */

/* Текущий сокет и сигнал потоку. ws_cb выполняется в потоке HTTP-сервера,
 * сессия — в web_ws. */
struct ws {
	int fd;             /* сокет вебсокета, -1 — клиента нет */
	struct k_spinlock lock;
};
static struct ws ws __dtcm_bss_section;
static K_SEM_DEFINE(ws_sem, 0, 1);

/*
 * Буфер разбора для websocket_register, общий на все апгрейды: новая
 * сессия вытесняет старую, поэтому буфером одновременно делятся не
 * больше двух контекстов (старый всё равно умирает).
 */
static uint8_t ws_rx_buf[WS_RX_BUF_LEN] __dtcm_bss_section;

static int ws_cb(int ws_sock, struct http_request_ctx *request_ctx, void *user_data)
{
	ARG_UNUSED(user_data);

	if (!web_session_check(request_ctx)) {
		/* 101 уже ушёл: закрыть сокет — всё, что можно сделать. */
		return -EACCES;
	}

	k_spinlock_key_t key = k_spin_lock(&ws.lock);
	int old = ws.fd;

	ws.fd = ws_sock;
	k_spin_unlock(&ws.lock, key);

	if (old >= 0) {
		/* Новый клиент вытесняет старого: старая сессия кончится
		 * по ошибке recv на следующем круге. */
		(void)websocket_unregister(old);
	}
	k_sem_give(&ws_sem);
	return 0;
}

/* Сервер пишет detail->path_len при апгрейде: detail не const и в RAM. */
static struct http_resource_detail_websocket ws_detail __dtcm_data_section = {
	.common = {
		.type = HTTP_RESOURCE_TYPE_WEBSOCKET,
	},
	.ws_sock = -1,
	.cb = ws_cb,
	.data_buffer = ws_rx_buf,
	.data_buffer_len = sizeof(ws_rx_buf),
};

HTTP_RESOURCE_DEFINE(moxa_ws_resource, moxa_http, "/ws", &ws_detail);

/* Стек в DTCM (W0.5): K_THREAD_DEFINE кладёт его в .noinit (SRAM) */
Z_KERNEL_STACK_DEFINE_IN(ws_stack, WS_STACK_SIZE, __dtcm_bss_section);
static struct k_thread ws_thread __dtcm_bss_section;

static char stats_buf[320] __dtcm_bss_section;
static uint8_t mon_rec[MON_REC_LEN + MON_DATA_MAX] __dtcm_bss_section;
static uint8_t mon_frame[6 + MON_DATA_MAX] __dtcm_bss_section;

/* ------------------------------------------------------------------ */
/* Счётчики                                                            */
/* ------------------------------------------------------------------ */

static void stats_send(int fd)
{
	int off = snprintf(stats_buf, sizeof(stats_buf),
			   "{\"t\":\"stats\",\"up\":%u,\"p\":[",
			   (unsigned)(k_uptime_get() / 1000));

	if (off <= 0 || (size_t)off >= sizeof(stats_buf)) {
		return;
	}

	for (int i = 0; i < uart_port_count() && (size_t)off < sizeof(stats_buf) - 40;
	     i++) {
		struct port_stats st;
		uint8_t ip[4];
		uint16_t port;
		enum bridge_client_mode mode;
		int client = 0;

		uart_port_stats(i, &st, false);
		if (bridge_client_info(i, ip, &port, &mode) == 0) {
			client = (mode == BRIDGE_CLIENT_RAW) ? 1 : 2;
		}
		off += snprintf(stats_buf + off, sizeof(stats_buf) - off,
				 "%s[%u,%u,%u,%u]", i ? "," : "",
				 (unsigned)st.rx_bytes, (unsigned)st.tx_bytes,
				 client,
				 (unsigned)(st.overrun + st.parity_err +
					     st.framing_err));
	}
	off += snprintf(stats_buf + off, sizeof(stats_buf) - off, "]}");

	if (off > 0 && (size_t)off < sizeof(stats_buf)) {
		int sent = websocket_send_msg(fd, (const uint8_t *)stats_buf,
					      (size_t)off, WEBSOCKET_OPCODE_DATA_TEXT,
					      false, true, WS_SEND_TIMEOUT_MS);
		if (sent < 0) {
			/* Клиент не читает или ушёл: сессия закончится
			 * по recv на следующем круге, но видно в логе */
			LOG_WRN("websocket: stats send failed (%d)", sent);
		}
	}
}

/* Отдать все записи монитора бинарными кадрами. */
static void mon_drain(int fd)
{
	for (;;) {
		int n = web_mon_read(mon_rec, sizeof(mon_rec));

		if (n <= 0) {
			break;
		}
		uint16_t dlen;

		memcpy(&dlen, mon_rec + 6, sizeof(dlen));
		/* Кадр на WS — запись без dlen */
		memcpy(mon_frame, mon_rec, 6);
		memcpy(mon_frame + 6, mon_rec + MON_REC_LEN, dlen);
		if (websocket_send_msg(fd, mon_frame, 6 + dlen,
				       WEBSOCKET_OPCODE_DATA_BINARY,
				       false, true, WS_SEND_TIMEOUT_MS) < 0) {
			/* Клиент ушёл: не сливаем остаток кольца, сессия
			 * закончится по recv на следующем круге */
			LOG_WRN("websocket: monitor send failed, drain stopped");
			break;
		}
	}
}

/* ------------------------------------------------------------------ */
/* Сообщения клиента                                                   */
/* ------------------------------------------------------------------ */

struct ws_msg {
	char t[8];
	int32_t n;
	char b64[260];  /* 192 байта -> base64 ровно 256 символов + NUL */
};
static const struct json_obj_descr ws_msg_descr[] = {
	JSON_OBJ_DESCR_PRIM(struct ws_msg, t, JSON_TOK_STRING_BUF),
	JSON_OBJ_DESCR_PRIM(struct ws_msg, n, JSON_TOK_NUMBER),
	JSON_OBJ_DESCR_PRIM(struct ws_msg, b64, JSON_TOK_STRING_BUF),
};

static void msg_handle(int fd, char *msg)
{
	struct ws_msg m;

	int64_t bitmap;

	memset(&m, 0, sizeof(m));
	bitmap = json_obj_parse(msg, strlen(msg), ws_msg_descr,
				ARRAY_SIZE(ws_msg_descr), &m);
	if (bitmap < 0 || (bitmap & 0x3) != 0x3) {
		/* Не JSON или нет t/n */
		return;
	}

	if (strcmp(m.t, "mon") == 0) {
		if (m.n == 0) {
			web_mon_set(-1);
		} else if (m.n >= 1 && m.n <= uart_port_count()) {
			web_mon_set(m.n - 1);
		}
	} else if (strcmp(m.t, "send") == 0) {
		uint8_t data[192];
		size_t dlen = 0;

		if (!(bitmap & 4)) {
			return; /* нет b64 */
		}

		if (m.n < 1 || m.n > uart_port_count()) {
			return;
		}
		if (base64_decode(data, sizeof(data), &dlen, (const uint8_t *)m.b64,
				   strlen(m.b64)) < 0) {
			return;
		}
		size_t put = uart_port_write(m.n - 1, data, dlen);

		/* Наш TX в монитор — то же самое, что эхо в mock */
		if (put > 0) {
			web_mon_tap(m.n - 1, true, data, put);
		}
	}
}

/* ------------------------------------------------------------------ */
/* Сессия                                                              */
/* ------------------------------------------------------------------ */

static void ws_session(int fd)
{
	uint8_t rxb[WS_MSG_LEN];
	int64_t last_stats = 0;

	LOG_INF("websocket session started");
	for (;;) {
		int64_t now = k_uptime_get();

		if (now - last_stats >= WS_STATS_MS) {
			stats_send(fd);
			last_stats = now;
		}
		mon_drain(fd);

		uint32_t type = 0;
		uint64_t rem = 0;
		int ret = websocket_recv_msg(fd, rxb, sizeof(rxb), &type, &rem,
					     WS_RECV_TIMEOUT_MS);

		if (ret == -EAGAIN) {
			continue;
		}
		if (ret < 0) {
			break;
		}
		if (type & WEBSOCKET_FLAG_PING) {
			uint8_t pong[16];
			size_t plen = (size_t)MIN(ret, (int)sizeof(pong));

			if (plen > 0) {
				memcpy(pong, rxb, plen);
			}
			(void)websocket_send_msg(fd, pong, plen, WEBSOCKET_OPCODE_PONG,
						 false, true, WS_SEND_TIMEOUT_MS);
			continue;
		}
		if (type & WEBSOCKET_FLAG_CLOSE) {
			break;
		}
		if (rem > 0) {
			/* Сообщение больше буфера: сбросить остаток и игнор */
			while (rem > 0) {
				ret = websocket_recv_msg(fd, rxb, sizeof(rxb), &type,
							 &rem, WS_RECV_TIMEOUT_MS);
				if (ret < 0) {
					break;
				}
			}
			if (ret < 0) {
				break;
			}
			continue;
		}
		if (type & WEBSOCKET_FLAG_TEXT) {
			rxb[MIN(ret, (int)sizeof(rxb) - 1)] = '\0';
			msg_handle(fd, (char *)rxb);
		}
		/* Бинарные от клиента игнорируем */
	}

	/* Выход: unregister только если сокет ещё наш — при вытеснении
	 * его уже снял ws_cb. */
	k_spinlock_key_t key = k_spin_lock(&ws.lock);
	bool owned = (ws.fd == fd);

	if (owned) {
		ws.fd = -1;
	}
	k_spin_unlock(&ws.lock, key);

	if (owned) {
		(void)websocket_unregister(fd);
	}
	/* Монитор отпустить: фронт подпишется заново при reconnect */
	uint32_t dropped = web_mon_dropped();

	web_mon_set(-1);
	LOG_INF("websocket session ended, monitor dropped %u bytes", (unsigned)dropped);
}

static void ws_entry(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	for (;;) {
		k_sem_take(&ws_sem, K_FOREVER);

		k_spinlock_key_t key = k_spin_lock(&ws.lock);
		int fd = ws.fd;

		k_spin_unlock(&ws.lock, key);

		if (fd < 0) {
			continue;
		}
		ws_session(fd);
	}
}

static int ws_init(void)
{
	/* Spinlock'и обнулены (DTCM BSS) — это и есть несъёмное состояние */
	ring_buf_init(&mon.rb, sizeof(mon.mem), mon.mem);
	mon.port = -1;

	ws.fd = -1;

	(void)k_thread_create(&ws_thread, ws_stack, K_THREAD_STACK_SIZEOF(ws_stack),
			      ws_entry, NULL, NULL, NULL, WS_PRIO, 0, K_NO_WAIT);
	k_thread_name_set(&ws_thread, "web_ws");
	return 0;
}
SYS_INIT(ws_init, APPLICATION, 90);
