/*
 * web: REST портов (W2): GET /api/ports, PUT /api/ports/N,
 * POST /api/ports/N/kick, POST /api/ports/N/reset-stats.
 *
 * Формат ответов — как в web/src/api/mock.js. Порты нумеруются с 1,
 * как в shell. Применяет и сохраняет через модуль config (W0.3/W0.4) —
 * та же логика, что у shell-команды port.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/data/json.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/http/server.h>

#include "bridge.h"
#include "config.h"
#include "uart_port.h"
#include "web.h"

LOG_MODULE_REGISTER(web_api_ports, LOG_LEVEL_INF);

/* ------------------------------------------------------------------ */
/* JSON-описание порта                                                 */
/* ------------------------------------------------------------------ */

static size_t port_json(char *buf, size_t size, int idx)
{
	struct config_port saved;
	struct line_cfg live;
	struct port_stats st;
	uint8_t cipa[4] = { 0 };
	uint16_t cport = 0;
	enum bridge_client_mode cmode = BRIDGE_CLIENT_NONE;
	static const char *const stop_str[] = { "1", "1.5", "2" };
	char cbuf[64];
	size_t len;

	/* cfg — сохранённое во flash (при записи -ENOENT заводское);
	 * active — то, что реально стоит на UART, отдаём только когда
	 * RFC2217-клиент его изменил.
	 */
	(void)config_port_load(idx + 1, &saved);
	uart_port_get_cfg(idx, &live);
	uart_port_stats(idx, &st, false);

	if (bridge_client_info(idx, cipa, &cport, &cmode) == 0) {
		snprintf(cbuf, sizeof(cbuf),
			 "{\"ip\":\"%u.%u.%u.%u\",\"port\":%u,\"mode\":\"%s\"}",
			 cipa[0], cipa[1], cipa[2], cipa[3], cport,
			 cmode == BRIDGE_CLIENT_RAW ? "raw" : "rfc");
	} else {
		snprintf(cbuf, sizeof(cbuf), "null");
	}

	len = snprintf(buf, size,
			"{\"n\":%d,\"uart\":\"%s\",\"dma\":%s,"
			"\"cfg\":{\"baud\":%u,\"bits\":%u,\"parity\":\"%c\","
			"\"stop\":\"%s\"}",
			idx + 1, uart_port_name(idx),
			uart_port_is_dma(idx) ? "true" : "false",
			saved.cfg.baud, saved.cfg.data_bits,
			"NOE"[saved.cfg.parity], stop_str[saved.cfg.stop_bits]);

	if (line_cfg_diff(&saved.cfg, &live)) {
		len += snprintf(buf + len, size - len,
				",\"active\":{\"baud\":%u,\"bits\":%u,"
				"\"parity\":\"%c\",\"stop\":\"%s\"}",
				live.baud, live.data_bits,
				"NOE"[live.parity], stop_str[live.stop_bits]);
	}

	len += snprintf(buf + len, size - len,
			",\"raw_port\":%u,\"rfc_port\":%u,\"client\":%s,"
			"\"stats\":{\"rx\":%u,\"tx\":%u,\"rx_dropped\":%u,"
			"\"overrun\":%u,\"parity\":%u,\"framing\":%u,"
			"\"breaks\":%u}}",
			bridge_tcp_port(idx), bridge_rfc2217_port(idx), cbuf,
			st.rx_bytes, st.tx_bytes, st.rx_dropped, st.overrun,
			st.parity_err, st.framing_err, st.breaks);

	return len;
}

/* ------------------------------------------------------------------ */
/* GET /api/ports                                                      */
/* ------------------------------------------------------------------ */

#define PORTS_BUF_SIZE 2800 /* 7 портов + запас на "active" (7 × ~60 B) */

static int ports_list_cb(struct http_client_ctx *client,
			 enum http_transaction_status status,
			 const struct http_request_ctx *request_ctx,
			 struct http_response_ctx *response_ctx,
			 void *user_data)
{
	static char buf[PORTS_BUF_SIZE] __dtcm_bss_section;

	ARG_UNUSED(client);
	ARG_UNUSED(user_data);

	/* На GET сервер один раз вызывает с DATA_FINAL, ответ — сразу */
	if (status != HTTP_SERVER_REQUEST_DATA_FINAL) {
		return 0;
	}
	if (!web_session_check(request_ctx)) {
		web_error(response_ctx, HTTP_401_UNAUTHORIZED, "Требуется вход");
		return 0;
	}

	int len = 0;

	buf[len++] = '[';
	for (int i = 0; i < uart_port_count(); i++) {
		if (i != 0) {
			buf[len++] = ',';
		}
		len += (int)port_json(buf + len, sizeof(buf) - (size_t)len, i);
	}
	buf[len++] = ']';

	web_json_response(response_ctx, HTTP_200_OK, buf, (size_t)len);
	return 0;
}

/* Сервер пишет detail->path_len/holder при запросах (v4.5): не const, в RAM */
static struct http_resource_detail_dynamic ports_list_detail __dtcm_data_section = {
	.common = {
		.type = HTTP_RESOURCE_TYPE_DYNAMIC,
		.bitmask_of_supported_http_methods = BIT(HTTP_GET),
	},
	.cb = ports_list_cb,
};

HTTP_RESOURCE_DEFINE(api_ports_resource, moxa_http, "/api/ports", &ports_list_detail);

/* ------------------------------------------------------------------ */
/* PUT /api/ports/N                                                    */
/* ------------------------------------------------------------------ */

struct port_put_user {
	struct web_post_ctx c;
	int port; /* номер порта 1..7 */
};

struct port_put_body {
	uint32_t baud;
	uint8_t bits;
	char parity[2];
	char stop[4];
};

static const struct json_obj_descr port_put_descr[] = {
	JSON_OBJ_DESCR_PRIM(struct port_put_body, baud, JSON_TOK_NUMBER),
	JSON_OBJ_DESCR_PRIM(struct port_put_body, bits, JSON_TOK_NUMBER),
	JSON_OBJ_DESCR_PRIM(struct port_put_body, parity, JSON_TOK_STRING_BUF),
	JSON_OBJ_DESCR_PRIM(struct port_put_body, stop, JSON_TOK_STRING_BUF),
};

static int port_put_cb(struct http_client_ctx *client,
		       enum http_transaction_status status,
		       const struct http_request_ctx *request_ctx,
		       struct http_response_ctx *response_ctx,
		       void *user_data)
{
	struct port_put_user *u = user_data;

	ARG_UNUSED(client);

	if (web_post_preamble(&u->c, status, request_ctx)) {
		return 0;
	}
	if (!u->c.authorized) {
		web_error(response_ctx, HTTP_401_UNAUTHORIZED, "Требуется вход");
		return 0;
	}
	if (!u->c.json_ct) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST, "неверный Content-Type");
		return 0;
	}
	if (u->c.overflow) {
		web_error(response_ctx, HTTP_413_PAYLOAD_TOO_LARGE,
			  "тело запроса слишком большое");
		return 0;
	}

	struct port_put_body b = { 0 };
	struct config_port cp;
	struct line_cfg cur;
	int64_t bitmap;

	bitmap = json_obj_parse((char *)u->c.body, u->c.body_len, port_put_descr,
				ARRAY_SIZE(port_put_descr), &b);
	if (bitmap < 0) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST, "некорректный JSON");
		return 0;
	}
	if (bitmap != (((int64_t)1 << ARRAY_SIZE(port_put_descr)) - 1)) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST, "не хватает полей");
		return 0;
	}

	int parity = web_parity_from_str(b.parity);
	int stop = web_stop_from_str(b.stop);

	if (parity < 0 || stop < 0) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST,
			  "неверный parity или stop");
		return 0;
	}

	uart_port_get_cfg(u->port - 1, &cur);
	cp.cfg.baud = b.baud;
	cp.cfg.data_bits = b.bits;
	cp.cfg.parity = (uint8_t)parity;
	cp.cfg.stop_bits = (uint8_t)stop;
	cp.cfg.flow = cur.flow;

	int err = config_apply_port(u->port, &cp);

	if (err == -EINVAL) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST, "неверные параметры порта");
		return 0;
	}
	if (err != 0) {
		web_error(response_ctx, HTTP_500_INTERNAL_SERVER_ERROR,
			  "ошибка применения");
		return 0;
	}

	/* Новое состояние порта (mock: PUT возвращает объект порта).
	 * Буфер static: сервер шлёт тело ПОСЛЕ возврата колбэка (см. web.h),
	 * локальный стек к тому моменту уже мёртв.
	 */
	static char pbuf[384] __dtcm_bss_section;
	size_t l = port_json(pbuf, sizeof(pbuf), u->port - 1);

	web_json_response(response_ctx, HTTP_200_OK, pbuf, l);
	return 0;
}

#define MOXA_PORT_PUT_RESOURCE(n)                                                    \
	static uint8_t port_put_buf_##n[WEB_BODY_MAX] __dtcm_bss_section;             \
	static struct port_put_user port_put_user_##n __dtcm_data_section = {         \
		.c = { .body = port_put_buf_##n, .body_max = WEB_BODY_MAX },           \
		.port = (n),                                                           \
	};                                                                             \
	static struct http_resource_detail_dynamic port_put_detail_##n __dtcm_data_section = { \
		.common = {                                                          \
			.type = HTTP_RESOURCE_TYPE_DYNAMIC,                          \
			.bitmask_of_supported_http_methods = BIT(HTTP_PUT),          \
		},                                                                   \
		.cb = port_put_cb,                                                   \
		.user_data = &port_put_user_##n,                                     \
	};                                                                           \
	HTTP_RESOURCE_DEFINE(api_port_put_##n, moxa_http, "/api/ports/" #n, &port_put_detail_##n);

MOXA_PORT_PUT_RESOURCE(1)
MOXA_PORT_PUT_RESOURCE(2)
MOXA_PORT_PUT_RESOURCE(3)
MOXA_PORT_PUT_RESOURCE(4)
MOXA_PORT_PUT_RESOURCE(5)
MOXA_PORT_PUT_RESOURCE(6)
MOXA_PORT_PUT_RESOURCE(7)

/* ------------------------------------------------------------------ */
/* POST /api/ports/N/kick, POST /api/ports/N/reset-stats               */
/* ------------------------------------------------------------------ */

/*
 * Тело {} не используется, нужен только единый протокол (auth, CT):
 * c.body = NULL (нулевая инициализация), преамбула это допускает.
 */
struct port_op_user {
	struct web_post_ctx c;
	int port;
};

static int port_kick_cb(struct http_client_ctx *client,
			enum http_transaction_status status,
			const struct http_request_ctx *request_ctx,
			struct http_response_ctx *response_ctx,
			void *user_data)
{
	struct port_op_user *u = user_data;

	ARG_UNUSED(client);

	if (web_post_preamble(&u->c, status, request_ctx)) {
		return 0;
	}
	if (!u->c.authorized) {
		web_error(response_ctx, HTTP_401_UNAUTHORIZED, "Требуется вход");
		return 0;
	}
	if (!u->c.json_ct) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST, "неверный Content-Type");
		return 0;
	}
	(void)bridge_client_kick(u->port - 1);
	web_no_content(response_ctx);
	return 0;
}

#define MOXA_PORT_KICK_RESOURCE(n)                                                   \
	static struct port_op_user port_kick_user_##n __dtcm_data_section = { .port = (n) }; \
	static struct http_resource_detail_dynamic port_kick_detail_##n __dtcm_data_section = { \
		.common = {                                                          \
			.type = HTTP_RESOURCE_TYPE_DYNAMIC,                          \
			.bitmask_of_supported_http_methods = BIT(HTTP_POST),         \
		},                                                                   \
		.cb = port_kick_cb,                                                  \
		.user_data = &port_kick_user_##n,                                    \
	};                                                                           \
	HTTP_RESOURCE_DEFINE(api_port_kick_##n, moxa_http, "/api/ports/" #n "/kick", &port_kick_detail_##n);

static int port_reset_stats_cb(struct http_client_ctx *client,
			       enum http_transaction_status status,
			       const struct http_request_ctx *request_ctx,
			       struct http_response_ctx *response_ctx,
			       void *user_data)
{
	struct port_op_user *u = user_data;

	ARG_UNUSED(client);

	if (web_post_preamble(&u->c, status, request_ctx)) {
		return 0;
	}
	if (!u->c.authorized) {
		web_error(response_ctx, HTTP_401_UNAUTHORIZED, "Требуется вход");
		return 0;
	}
	if (!u->c.json_ct) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST, "неверный Content-Type");
		return 0;
	}
	uart_port_stats(u->port - 1, NULL, true);
	web_no_content(response_ctx);
	return 0;
}

#define MOXA_PORT_RESET_STATS_RESOURCE(n)                                            \
	static struct port_op_user port_reset_user_##n __dtcm_data_section = { .port = (n) }; \
	static struct http_resource_detail_dynamic port_reset_detail_##n __dtcm_data_section = { \
		.common = {                                                          \
			.type = HTTP_RESOURCE_TYPE_DYNAMIC,                          \
			.bitmask_of_supported_http_methods = BIT(HTTP_POST),         \
		},                                                                   \
		.cb = port_reset_stats_cb,                                           \
		.user_data = &port_reset_user_##n,                                   \
	};                                                                           \
	HTTP_RESOURCE_DEFINE(api_port_reset_stats_##n, moxa_http, "/api/ports/" #n "/reset-stats", &port_reset_detail_##n);

MOXA_PORT_KICK_RESOURCE(1)
MOXA_PORT_KICK_RESOURCE(2)
MOXA_PORT_KICK_RESOURCE(3)
MOXA_PORT_KICK_RESOURCE(4)
MOXA_PORT_KICK_RESOURCE(5)
MOXA_PORT_KICK_RESOURCE(6)
MOXA_PORT_KICK_RESOURCE(7)

MOXA_PORT_RESET_STATS_RESOURCE(1)
MOXA_PORT_RESET_STATS_RESOURCE(2)
MOXA_PORT_RESET_STATS_RESOURCE(3)
MOXA_PORT_RESET_STATS_RESOURCE(4)
MOXA_PORT_RESET_STATS_RESOURCE(5)
MOXA_PORT_RESET_STATS_RESOURCE(6)
MOXA_PORT_RESET_STATS_RESOURCE(7)
