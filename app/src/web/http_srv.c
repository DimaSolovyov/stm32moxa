/*
 * W1: HTTP-сервер на порту 80 (веб-интерфейс).
 *
 * Статика: web/dist/index.html, сжатый в CMake (gzip), отдаётся на /
 * без авторизации. Динамика: GET /api/info; остальной REST (W2) —
 * в api_*.c, сессии и логин — в auth.c, WebSocket (W4) — в ws.c.
 * Все пути /api/ и /ws требуют сессию, кроме /api/login.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/linker/section_tags.h>
#include <zephyr/net/http/server.h>
#include <zephyr/net/http/service.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/socket.h>
#include <zephyr/sys/cpu_load.h>

#include "web.h"

LOG_MODULE_REGISTER(web_http, LOG_LEVEL_INF);

/* Края RAM-образа (линка), общий объём SRAM — из devicetree */
extern char _image_ram_start[];
extern char _image_ram_end[];

static const uint16_t port80 = 80;

/* ------------------------------------------------------------------ */
/* Статика: фронт (один файл, всё встроено Vite-ом)                   */
/* ------------------------------------------------------------------ */

static const uint8_t index_gz[] = {
#include "web/index.html.gz.inc"
};

/* Сервер пишет detail->path_len при каждом запросе (v4.5): не const, в RAM */
static struct http_resource_detail_static index_detail __dtcm_data_section = {
	.common = {
		.type = HTTP_RESOURCE_TYPE_STATIC,
		.bitmask_of_supported_http_methods = BIT(HTTP_GET),
		.content_encoding = "gzip",
		.content_type = "text/html",
	},
	.static_data = index_gz,
	.static_data_len = sizeof(index_gz),
};

HTTP_RESOURCE_DEFINE(index_html_resource, moxa_http, "/", &index_detail);

/* ------------------------------------------------------------------ */
/* GET /api/info                                                       */
/* ------------------------------------------------------------------ */

#define INFO_BUF_SIZE 256

static int info_cb(struct http_client_ctx *client, enum http_transaction_status status,
		   const struct http_request_ctx *request_ctx,
		   struct http_response_ctx *response_ctx, void *user_data)
{
	static char buf[INFO_BUF_SIZE] __dtcm_bss_section;
	static const struct http_header hdr = { .name = "Content-Type",
						 .value = "application/json" };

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

	struct net_if *iface = net_if_get_default();
	struct net_in_addr ip;
	char ipstr[INET_ADDRSTRLEN] = "0.0.0.0";
	char macstr[sizeof("xx:xx:xx:xx:xx:xx")] = "00:00:00:00:00:00";
	bool link_up = false;
	uint32_t cpu_pct = 0;
	int load = cpu_load_get(true); /* промилле, окно сбрасываем */

	if (load >= 0) {
		cpu_pct = (uint32_t)(load / 10);
	}

	if (iface != NULL) {
		link_up = net_if_is_up(iface);

		if (net_if_ipv4_get_global_addr(iface, NET_ADDR_PREFERRED) != NULL) {
			ip = *net_if_ipv4_get_global_addr(iface, NET_ADDR_PREFERRED);
			(void)zsock_inet_ntop(AF_INET, &ip, ipstr, sizeof(ipstr));
		}

		const struct net_linkaddr *la = net_if_get_link_addr(iface);

		if (la != NULL && la->len == 6) {
			(void)snprintf(macstr, sizeof(macstr), "%02x:%02x:%02x:%02x:%02x:%02x",
				       la->addr[0], la->addr[1], la->addr[2],
				       la->addr[3], la->addr[4], la->addr[5]);
		}
	}
	int len = snprintf(buf, sizeof(buf),
			   "{\"fw\":\"%s\",\"build\":\"%s\",\"mac\":\"%s\","
			   "\"ip\":\"%s\",\"uptime_s\":%ld,"
			   "\"link\":{\"up\":%s,\"speed\":100,\"duplex\":\"full\"},"
			   "\"ram\":{\"used\":%u,\"total\":%u},\"cpu_pct\":%u}",
			   CONFIG_MOXA_FW_VERSION, __DATE__ " " __TIME__,
			   macstr, ipstr, (long)(k_uptime_get() / 1000),
			   link_up ? "true" : "false",
			   (uint32_t)((char *)&_image_ram_end - (char *)&_image_ram_start),
			   (uint32_t)DT_REG_SIZE(DT_CHOSEN(zephyr_sram)),
			   cpu_pct);

	if (len < 0 || (size_t)len >= sizeof(buf)) {
		return -ENOMEM;
	}

	response_ctx->status = HTTP_200_OK;
	response_ctx->headers = &hdr;
	response_ctx->header_count = 1;
	response_ctx->body = (const uint8_t *)buf;
	response_ctx->body_len = len;
	response_ctx->final_chunk = true;

	return 0;
}

static struct http_resource_detail_dynamic info_detail __dtcm_data_section = {
	.common = {
		.type = HTTP_RESOURCE_TYPE_DYNAMIC,
		.bitmask_of_supported_http_methods = BIT(HTTP_GET),
	},
	.cb = info_cb,
};

HTTP_RESOURCE_DEFINE(api_info_resource, moxa_http, "/api/info", &info_detail);

/* ------------------------------------------------------------------ */

/* Порт 80; backlog 10 как в семпле; ресурсов fallback нет — 404. */
HTTP_SERVICE_DEFINE(moxa_http, NULL, &port80,
		    CONFIG_HTTP_SERVER_MAX_CLIENTS, 10, NULL, NULL, NULL);
