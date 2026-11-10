/*
 * web: REST сети (W2): GET /api/net, PUT /api/net.
 *
 * ip/prefix/gw/dns/hostname — сохранённые настройки (в режиме DHCP
 * тоже, mock.js: "ip/prefix/gw/dns" — saved config). "current" —
 * фактический адрес интерфейса. В DHCP DNS от сервера не доступен
 * (DNS_RESOLVER не включён, опция DHCP-клиентом не сохраняется) —
 * "dns":"" и UI показывает «—».
 *
 * Остаток аренды (lease_s) — по переходу состояния в BOUND: в
 * v4.5 нет события «DHCP bound», есть только общее время аренды.
 *
 * Формат ответов — как в web/src/api/mock.js.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/data/json.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/http/server.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/net_ip.h>

#include "config.h"
#include "net_mgr.h"
#include "web.h"

LOG_MODULE_REGISTER(web_api_net, LOG_LEVEL_INF);

#define NET_BUF_SIZE 384

/* ------------------------------------------------------------------ */
/* JSON-описание сети                                                  */
/* ------------------------------------------------------------------ */

static bool ip4_is_zero(const uint8_t ip[4])
{
	return (ip[0] | ip[1] | ip[2] | ip[3]) == 0;
}

static uint8_t netmask_to_prefix(const uint8_t m[4])
{
	uint8_t p = 0;

	for (size_t i = 0; i < 32; i++) {
		if (m[i >> 3] & (0x80 >> (i & 7))) {
			p++;
		} else {
			break;
		}
	}
	return p;
}

#if defined(CONFIG_NET_DHCPV4) && defined(CONFIG_NET_NATIVE_IPV4)
/* Переход в BOUND: только первое обращение после смены состояния. */
static enum net_dhcpv4_state dhcp_last_state;
static int64_t dhcp_bound_at;
static uint32_t dhcp_lease_total;
#endif

static size_t net_current_json(char *buf, size_t size, const struct config_net *n)
{
	char ipstr[INET_ADDRSTRLEN] = "";
	char gwstr[INET_ADDRSTRLEN] = "";
	char srvstr[INET_ADDRSTRLEN] = "";

	if (n->mode == NET_MGR_MODE_STATIC) {
		web_ip4_str(n->ip, ipstr, sizeof(ipstr));
		if (!ip4_is_zero(n->gw)) {
			web_ip4_str(n->gw, gwstr, sizeof(gwstr));
		}
		return snprintf(buf, size,
				"{\"source\":\"static\",\"state\":\"bound\","
				"\"ip\":\"%s\",\"prefix\":%u,\"gw\":\"%s\","
				"\"dns\":\"%s\"}",
				ipstr, n->prefix, gwstr,
				n->dns[0] != '\0' ? n->dns : "");
	}

	struct net_if *iface = net_if_get_default();
	struct net_in_addr *addr;

	if (iface == NULL ||
	    (addr = net_if_ipv4_get_global_addr(iface, NET_ADDR_PREFERRED)) ==
		    NULL) {
		return snprintf(buf, size,
				"{\"source\":\"dhcp\",\"state\":\"requesting\","
				"\"ip\":\"\",\"prefix\":0,\"gw\":\"\",\"dns\":\"\"}");
	}

	(void)snprintf(ipstr, sizeof(ipstr), "%u.%u.%u.%u",
		       addr->s4_addr[0], addr->s4_addr[1],
		       addr->s4_addr[2], addr->s4_addr[3]);

	uint8_t prefix = 0;
	uint32_t lease_s = 0;
	bool has_srv = false;

#if defined(CONFIG_NET_DHCPV4) && defined(CONFIG_NET_NATIVE_IPV4)
	struct net_if_dhcpv4 *dh = &iface->config.dhcpv4;

	if (!ip4_is_zero(dh->netmask.s4_addr)) {
		prefix = netmask_to_prefix(dh->netmask.s4_addr);
	}
	if (!ip4_is_zero(dh->gw.s4_addr)) {
		web_ip4_str(dh->gw.s4_addr, gwstr, sizeof(gwstr));
	}
	if (dh->state == NET_DHCPV4_BOUND &&
	    dhcp_last_state != NET_DHCPV4_BOUND) {
		dhcp_last_state = NET_DHCPV4_BOUND;
		dhcp_bound_at = k_uptime_get();
		dhcp_lease_total = dh->lease_time;
	}
	if (dhcp_last_state == NET_DHCPV4_BOUND && dhcp_lease_total > 0) {
		int64_t elapsed = (k_uptime_get() - dhcp_bound_at) / 1000;

		lease_s = (uint32_t)MAX((int64_t)0,
					(int64_t)dhcp_lease_total - elapsed);
	}
	if (!ip4_is_zero(dh->server_id.s4_addr)) {
		has_srv = true;
		web_ip4_str(dh->server_id.s4_addr, srvstr, sizeof(srvstr));
	}
#else
	ARG_UNUSED(ipstr);
	ARG_UNUSED(gwstr);
	ARG_UNUSED(srvstr);
#endif

	return snprintf(buf, size,
			"{\"source\":\"dhcp\",\"state\":\"bound\","
			"\"ip\":\"%s\",\"prefix\":%u,\"gw\":\"%s\","
			"\"dns\":\"\","
			"\"lease_s\":%u,\"server\":\"%s\"}",
			ipstr, prefix, gwstr, lease_s,
			has_srv ? srvstr : "");
}

static size_t net_json(char *buf, size_t size, const struct config_net *n)
{
	char ipstr[INET_ADDRSTRLEN];
	char gwstr[INET_ADDRSTRLEN];
	size_t len;

	web_ip4_str(n->ip, ipstr, sizeof(ipstr));
	web_ip4_str(n->gw, gwstr, sizeof(gwstr));

	len = (size_t)snprintf(buf, size,
			       "{\"mode\":\"%s\",\"ip\":\"%s\",\"prefix\":%u,"
			       "\"gw\":\"%s\",\"dns\":\"%s\","
			       "\"hostname\":\"%s\",\"web_port\":%d,"
			       "\"current\":",
			       n->mode == NET_MGR_MODE_STATIC ? "static"
							      : "dhcp",
			       ipstr, n->prefix, gwstr,
			       n->dns[0] != '\0' ? n->dns : "",
			       n->hostname, MOXA_WEB_HTTP_PORT);
	if (len >= size) {
		return len;
	}
	len += net_current_json(buf + len, size - len, n);
	if (len >= size) {
		return len;
	}
	buf[len++] = '}';
	return len;
}

/* ------------------------------------------------------------------ */
/* GET /api/net                                                        */
/* ------------------------------------------------------------------ */

static void net_get(const struct http_request_ctx *request_ctx,
		    struct http_response_ctx *response_ctx)
{
	static char buf[NET_BUF_SIZE] __dtcm_bss_section;

	if (!web_session_check(request_ctx)) {
		web_error(response_ctx, HTTP_401_UNAUTHORIZED, "Требуется вход");
		return;
	}

	struct config_net n;

	(void)config_net_load(&n); /* -ENOENT: в n заводские значения */
	web_json_response(response_ctx, HTTP_200_OK, buf,
			  net_json(buf, sizeof(buf), &n));
}

/* ------------------------------------------------------------------ */
/* PUT /api/net                                                        */
/* ------------------------------------------------------------------ */

static uint8_t net_put_buf[WEB_BODY_MAX] __dtcm_bss_section;

static struct web_post_ctx net_put_ctx __dtcm_data_section = {
	.body = net_put_buf,
	.body_max = WEB_BODY_MAX,
};

struct net_put_body {
	char mode[8];
	char ip[16];
	uint8_t prefix;
	char gw[16];
	char dns[CONFIG_MOXA_DNS_MAX_LEN];
	char hostname[NET_HOSTNAME_MAX_LEN + 1];
};

static const struct json_obj_descr net_put_descr[] = {
	JSON_OBJ_DESCR_PRIM(struct net_put_body, mode, JSON_TOK_STRING_BUF),
	JSON_OBJ_DESCR_PRIM(struct net_put_body, ip, JSON_TOK_STRING_BUF),
	JSON_OBJ_DESCR_PRIM(struct net_put_body, prefix, JSON_TOK_NUMBER),
	JSON_OBJ_DESCR_PRIM(struct net_put_body, gw, JSON_TOK_STRING_BUF),
	JSON_OBJ_DESCR_PRIM(struct net_put_body, dns, JSON_TOK_STRING_BUF),
	JSON_OBJ_DESCR_PRIM(struct net_put_body, hostname, JSON_TOK_STRING_BUF),
};

static void net_put(enum http_transaction_status status,
		    const struct http_request_ctx *request_ctx,
		    struct http_response_ctx *response_ctx)
{
	static char buf[NET_BUF_SIZE] __dtcm_bss_section;

	if (web_post_preamble(&net_put_ctx, status, request_ctx)) {
		return;
	}
	if (!net_put_ctx.authorized) {
		web_error(response_ctx, HTTP_401_UNAUTHORIZED, "Требуется вход");
		return;
	}
	if (!net_put_ctx.json_ct) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST,
			  "неверный Content-Type");
		return;
	}
	if (net_put_ctx.overflow) {
		web_error(response_ctx, HTTP_413_PAYLOAD_TOO_LARGE,
			  "тело запроса слишком большое");
		return;
	}

	struct net_put_body b = { 0 };
	struct net_in_addr a = { 0 };
	struct config_net n = { 0 };
	int64_t bitmap;

	bitmap = json_obj_parse((char *)net_put_ctx.body, net_put_ctx.body_len,
				net_put_descr, ARRAY_SIZE(net_put_descr), &b);
	if (bitmap < 0) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST, "некорректный JSON");
		return;
	}
	if (bitmap != (((int64_t)1 << ARRAY_SIZE(net_put_descr)) - 1)) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST, "не хватает полей");
		return;
	}

	if (strcmp(b.mode, "static") == 0) {
		n.mode = NET_MGR_MODE_STATIC;
	} else if (strcmp(b.mode, "dhcp") == 0) {
		n.mode = NET_MGR_MODE_DHCP;
	} else {
		web_error(response_ctx, HTTP_400_BAD_REQUEST, "неверный mode");
		return;
	}

	if (b.ip[0] != '\0' && net_addr_pton(AF_INET, b.ip, &a) != 0) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST, "неверный IP");
		return;
	}
	if (n.mode == NET_MGR_MODE_STATIC && ip4_is_zero(a.s4_addr)) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST,
			  "статический IP обязателен");
		return;
	}
	memcpy(n.ip, a.s4_addr, 4);
	n.prefix = b.prefix;

	if (b.gw[0] != '\0' && net_addr_pton(AF_INET, b.gw, &a) != 0) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST, "неверный gw");
		return;
	}
	memcpy(n.gw, a.s4_addr, 4);

	if (b.dns[0] != '\0' && net_addr_pton(AF_INET, b.dns, &a) != 0) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST, "неверный dns");
		return;
	}
	snprintf(n.dns, sizeof(n.dns), "%s", b.dns);

	if (b.hostname[0] == '\0') {
		web_error(response_ctx, HTTP_400_BAD_REQUEST,
			  "неверный hostname");
		return;
	}
	snprintf(n.hostname, sizeof(n.hostname), "%s", b.hostname);

	int err = config_apply_net(&n, 500);

	if (err == -EINVAL) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST,
			  "неверные параметры сети");
		return;
	}
	if (err != 0) {
		web_error(response_ctx, HTTP_500_INTERNAL_SERVER_ERROR,
			  "ошибка сохранения");
		return;
	}
	LOG_INF("net config applied (delay 500 ms)");

	web_json_response(response_ctx, HTTP_200_OK, buf,
			  net_json(buf, sizeof(buf), &n));
}

/*
 * Один ресурс на два метода: сервер возвращает первый ресурс с
 * совпавшим путём, второй ресурс с тем же путём не достроить.
 * GET — сервер один раз вызывает с DATA_FINAL; PUT — по фрагментам.
 */
static int net_cb(struct http_client_ctx *client,
		  enum http_transaction_status status,
		  const struct http_request_ctx *request_ctx,
		  struct http_response_ctx *response_ctx,
		  void *user_data)
{
	ARG_UNUSED(user_data);

	if (client->method == HTTP_GET) {
		if (status != HTTP_SERVER_REQUEST_DATA_FINAL) {
			return 0;
		}
		net_get(request_ctx, response_ctx);
	} else {
		net_put(status, request_ctx, response_ctx);
	}
	return 0;
}

/* Сервер пишет detail->path_len/holder при запросах (v4.5): не const, в RAM */
static struct http_resource_detail_dynamic net_detail __dtcm_data_section = {
	.common = {
		.type = HTTP_RESOURCE_TYPE_DYNAMIC,
		.bitmask_of_supported_http_methods = BIT(HTTP_GET) | BIT(HTTP_PUT),
	},
	.cb = net_cb,
	.user_data = &net_put_ctx,
};

HTTP_RESOURCE_DEFINE(api_net_resource, moxa_http, "/api/net", &net_detail);
