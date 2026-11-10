/*
 * web: экспорт/импорт конфигурации (W5): GET /api/config, PUT /api/config.
 *
 * Формат (одинаковый для экспорта и импорта):
 *   {
 *     "version": 1,
 *     "ports": [ {"n":1,"baud":115200,"bits":8,"parity":"N","stop":"1"}, ... ],
 *     "net":   { "mode":"static","ip":"...","prefix":24,"gw":"...","dns":"...",
 *                "hostname":"..." }
 *   }
 * Записи портов плоские (без вложенного cfg): JSON-библиотека v4.5
 * разбирает только плоские объекты (json_obj_parse), поэтому массив
 * "ports" разбирается вручную (cfg_skip_value / cfg_find_key).
 * "ports" и "net" опциональны, хотя бы одно требуется; порты, которых
 * в списке нет, сохраняют свою конфигурацию. Пароль (moxa/auth) не
 * экспортируется — только factory-reset.
 *
 * Импорт: всё валидируется сначала, потом применяется через сервисный
 * слой config (W0.4) — те же config_apply_port / config_apply_net, что
 * у отдельных эндпоинтов. Ответ — новый экспорт.
 *
 * Тело запроса больше WEB_BODY_MAX (7 портов + сеть ~550 Б): свой
 * буфер CFG_BODY_MAX, 413 при превышении.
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

LOG_MODULE_REGISTER(web_api_config, LOG_LEVEL_INF);

#define CFG_BODY_MAX 1024
#define CFG_BUF_SIZE 768
/* Сообщения ≤ 50 байт: web_error оборачивает их в {"error":"..."}
 * в свой буфер 64 Б. */
#define CFG_ERR_SIZE 64

/* ------------------------------------------------------------------ */
/* Экспорт (GET)                                                       */
/* ------------------------------------------------------------------ */

static const char *const stop_str[] = { "1", "1.5", "2" };

static size_t cfg_port_entry(char *buf, size_t size, int n)
{
	struct config_port p;

	(void)config_port_load(n, &p); /* -ENOENT: в p заводские значения */
	return (size_t)snprintf(buf, size,
				"{\"n\":%d,\"baud\":%u,\"bits\":%u,"
				"\"parity\":\"%c\",\"stop\":\"%s\"}",
				n, p.cfg.baud, p.cfg.data_bits,
				"NOE"[p.cfg.parity], stop_str[p.cfg.stop_bits]);
}

static size_t cfg_net_entry(char *buf, size_t size, const struct config_net *n)
{
	char ip[INET_ADDRSTRLEN];
	char gw[INET_ADDRSTRLEN];

	web_ip4_str(n->ip, ip, sizeof(ip));
	web_ip4_str(n->gw, gw, sizeof(gw));
	return (size_t)snprintf(buf, size,
				"{\"mode\":\"%s\",\"ip\":\"%s\",\"prefix\":%u,"
				"\"gw\":\"%s\",\"dns\":\"%s\","
				"\"hostname\":\"%s\"}",
				n->mode == NET_MGR_MODE_STATIC ? "static" : "dhcp",
				ip, n->prefix, gw, n->dns, n->hostname);
}

/* Сохранённая конфигурация (config_port_load / config_net_load), а не
 * live-состояние UART: экспорт должен воспроизводиться импортом. */
static size_t cfg_export(char *buf, size_t size, const struct config_net *net)
{
	int len = snprintf(buf, size, "{\"version\":1,\"ports\":[");

	for (int n = 1; n <= uart_port_count(); n++) {
		if (n > 1) {
			buf[len++] = ',';
		}
		len += (int)cfg_port_entry(buf + len, size - (size_t)len, n);
	}
	buf[len++] = ']';
	len += (int)snprintf(buf + len, size - (size_t)len, ",\"net\":");
	len += (int)cfg_net_entry(buf + len, size - (size_t)len, net);
	buf[len++] = '}';
	return (size_t)len;
}

static void cfg_get(const struct http_request_ctx *request_ctx,
		    struct http_response_ctx *response_ctx)
{
	static char buf[CFG_BUF_SIZE] __dtcm_bss_section;

	if (!web_session_check(request_ctx)) {
		web_error(response_ctx, HTTP_401_UNAUTHORIZED, "Требуется вход");
		return;
	}

	struct config_net n;

	(void)config_net_load(&n); /* -ENOENT: в n заводские значения */
	web_json_response(response_ctx, HTTP_200_OK, buf,
			  cfg_export(buf, sizeof(buf), &n));
}

/* ------------------------------------------------------------------ */
/* JSON-сканер: библиотека v4.5 не разбирает массивы объектов, формат  */
/* экспорта разбирем вручную. Строки пропускаются целиком, скобки     */
/* считаются — для этого формата достаточно.                          */
/* ------------------------------------------------------------------ */

static bool cfg_is_ws(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

/*
 * Пропустить JSON-значение, начинающееся в p. Возвращает указатель
 * ПОСЛЕ значения (пробелы не пропускает), NULL — некорректно.
 */
static const char *cfg_skip_value(const char *p)
{
	if (p == NULL || *p == '\0') {
		return NULL;
	}
	if (*p == '"') {
		const char *s = p + 1;

		while (*s != '\0') {
			if (*s == '\\' && s[1] != '\0') {
				s += 2;
			} else if (*s == '"') {
				return s + 1;
			} else {
				s++;
			}
		}
		return NULL;
	}
	if (*p == '{' || *p == '[') {
		char open = *p;
		char close = (open == '{') ? '}' : ']';
		int depth = 0;
		bool in_str = false;
		const char *s = p;

		while (*s != '\0') {
			char c = *s++;

			if (in_str) {
				if (c == '\\') {
					s++;
				} else if (c == '"') {
					in_str = false;
				}
			} else if (c == '"') {
				in_str = true;
			} else if (c == open) {
				depth++;
			} else if (c == close && --depth == 0) {
				return s;
			}
		}
		return NULL;
	}
	if (strncmp(p, "true", 4) == 0) {
		return p + 4;
	}
	if (strncmp(p, "false", 5) == 0) {
		return p + 5;
	}
	if (strncmp(p, "null", 4) == 0) {
		return p + 4;
	}
	if (*p == '-' || (*p >= '0' && *p <= '9')) {
		const char *s = p;

		if (*s == '-') {
			s++;
		}
		while (*s >= '0' && *s <= '9') {
			s++;
		}
		if (*s == '.') {
			s++;
			while (*s >= '0' && *s <= '9') {
				s++;
			}
		}
		return s;
	}
	return NULL;
}

/*
 * Найти ключ "key" в верхнем уровне объекта, начинающегося в p ('{').
 * Возвращает указатель на значение (пробелы пропущены), NULL — ключа
 * нет или JSON некорректен.
 */
static const char *cfg_find_key(const char *p, const char *key)
{
	size_t keylen = strlen(key);

	if (p == NULL || *p != '{') {
		return NULL;
	}
	p++;
	while (*p != '\0') {
		const char *c;

		while (cfg_is_ws(*p)) {
			p++;
		}
		if (*p == '}') {
			return NULL;
		}
		if (*p == ',') {
			p++;
			continue;
		}
		if (*p != '"') {
			return NULL;
		}
		const char *ks = p + 1;
		const char *ke = cfg_skip_value(p); /* после закрывающей кавышки */

		if (ke == NULL) {
			return NULL;
		}
		c = ke;
		while (cfg_is_ws(*c)) {
			c++;
		}
		if (*c != ':') {
			return NULL;
		}
		if ((size_t)(ke - 1 - ks) == keylen &&
		    strncmp(ks, key, keylen) == 0) {
			c++;
			while (cfg_is_ws(*c)) {
				c++;
			}
			return c;
		}
		/* Не наш ключ: пропустить его значение */
		c++;
		while (cfg_is_ws(*c)) {
			c++;
		}
		c = cfg_skip_value(c);
		if (c == NULL) {
			return NULL;
		}
		p = c;
	}
	return NULL;
}

/* ------------------------------------------------------------------ */
/* Импорт (PUT)                                                        */
/* ------------------------------------------------------------------ */

struct cfg_import_port {
	bool seen;
	int n;
	struct line_cfg cfg;
};

struct cfg_import_net {
	bool seen;
	struct config_net cfg;
};

struct cfg_import {
	struct cfg_import_port ports[8]; /* >= uart_port_count() */
	struct cfg_import_net net;
	int order[8];                    /* номера портов в порядке импорта */
	int order_len;
};

/* Один поток HTTP-сервера: общий статический, без блокировок */
static struct cfg_import cfg_imp __dtcm_bss_section;

struct cfg_port_body {
	int32_t n;
	uint32_t baud;
	uint8_t bits;
	char parity[2];
	char stop[4];
};

static const struct json_obj_descr cfg_port_descr[] = {
	JSON_OBJ_DESCR_PRIM(struct cfg_port_body, n, JSON_TOK_NUMBER),
	JSON_OBJ_DESCR_PRIM(struct cfg_port_body, baud, JSON_TOK_NUMBER),
	JSON_OBJ_DESCR_PRIM(struct cfg_port_body, bits, JSON_TOK_NUMBER),
	JSON_OBJ_DESCR_PRIM(struct cfg_port_body, parity, JSON_TOK_STRING_BUF),
	JSON_OBJ_DESCR_PRIM(struct cfg_port_body, stop, JSON_TOK_STRING_BUF),
};

#define CFG_PORT_FIELDS (((int64_t)1 << ARRAY_SIZE(cfg_port_descr)) - 1)

static int cfg_parse_port(const char *obj, size_t len, struct cfg_import *im,
			  char *err, size_t errsz)
{
	struct cfg_port_body b = { 0 };
	struct line_cfg cfg;
	int parity, stop;
	int64_t bitmap;

	bitmap = json_obj_parse((char *)obj, len, cfg_port_descr,
				ARRAY_SIZE(cfg_port_descr), &b);
	if (bitmap < 0 || bitmap != CFG_PORT_FIELDS) {
		snprintf(err, errsz, "ports: некорректная запись");
		return -1;
	}
	if (b.n < 1 || b.n > uart_port_count()) {
		snprintf(err, errsz, "порт %d вне диапазона", b.n);
		return -1;
	}
	if (im->ports[b.n - 1].seen) {
		snprintf(err, errsz, "порт %d задан дважды", b.n);
		return -1;
	}
	parity = web_parity_from_str(b.parity);
	stop = web_stop_from_str(b.stop);
	if (parity < 0 || stop < 0) {
		snprintf(err, errsz, "порт %d: неверный parity или stop", b.n);
		return -1;
	}

	cfg.baud = b.baud;
	cfg.data_bits = b.bits;
	cfg.parity = (uint8_t)parity;
	cfg.stop_bits = (uint8_t)stop;
	cfg.flow = LC_FLOW_NONE;
	if (!config_port_cfg_valid(&cfg)) {
		snprintf(err, errsz, "порт %d: неверные параметры", b.n);
		return -1;
	}

	im->ports[b.n - 1].seen = true;
	im->ports[b.n - 1].n = b.n;
	im->ports[b.n - 1].cfg = cfg;
	im->order[im->order_len++] = b.n;
	return 0;
}

/* arr указывает на '[', len — с обеими скобками */
static int cfg_parse_ports(const char *arr, size_t len, struct cfg_import *im,
			   char *err, size_t errsz)
{
	const char *p = arr + 1;
	const char *end = arr + len;

	while (p < end) {
		while (p < end && (cfg_is_ws(*p) || *p == ',')) {
			p++;
		}
		if (p >= end || *p == ']') {
			break;
		}
		if (*p != '{') {
			snprintf(err, errsz, "ports: некорректная запись");
			return -1;
		}
		const char *after = cfg_skip_value(p);

		if (after == NULL || after > end) {
			snprintf(err, errsz, "ports: некорректный JSON");
			return -1;
		}
		if (cfg_parse_port(p, (size_t)(after - p), im, err,
				  errsz) != 0) {
			return -1;
		}
		p = after;
	}
	if (p >= end || *p != ']') {
		snprintf(err, errsz, "ports: нет закрывающей скобки");
		return -1;
	}
	return 0;
}

struct cfg_net_body {
	char mode[8];
	char ip[16];
	uint8_t prefix;
	char gw[16];
	char dns[CONFIG_MOXA_DNS_MAX_LEN];
	char hostname[NET_HOSTNAME_MAX_LEN + 1];
};

static const struct json_obj_descr cfg_net_descr[] = {
	JSON_OBJ_DESCR_PRIM(struct cfg_net_body, mode, JSON_TOK_STRING_BUF),
	JSON_OBJ_DESCR_PRIM(struct cfg_net_body, ip, JSON_TOK_STRING_BUF),
	JSON_OBJ_DESCR_PRIM(struct cfg_net_body, prefix, JSON_TOK_NUMBER),
	JSON_OBJ_DESCR_PRIM(struct cfg_net_body, gw, JSON_TOK_STRING_BUF),
	JSON_OBJ_DESCR_PRIM(struct cfg_net_body, dns, JSON_TOK_STRING_BUF),
	JSON_OBJ_DESCR_PRIM(struct cfg_net_body, hostname, JSON_TOK_STRING_BUF),
};

#define CFG_NET_FIELDS (((int64_t)1 << ARRAY_SIZE(cfg_net_descr)) - 1)

/* obj указывает на '{', len — со скобками. Проверки те же, что в PUT /api/net */
static int cfg_parse_net(const char *obj, size_t len, struct cfg_import *im,
			 char *err, size_t errsz)
{
	struct cfg_net_body b = { 0 };
	struct net_in_addr a = { 0 };
	int64_t bitmap;

	bitmap = json_obj_parse((char *)obj, len, cfg_net_descr,
				ARRAY_SIZE(cfg_net_descr), &b);
	if (bitmap < 0 || bitmap != CFG_NET_FIELDS) {
		snprintf(err, errsz, "net: некорректная запись");
		return -1;
	}

	if (strcmp(b.mode, "static") == 0) {
		im->net.cfg.mode = NET_MGR_MODE_STATIC;
	} else if (strcmp(b.mode, "dhcp") == 0) {
		im->net.cfg.mode = NET_MGR_MODE_DHCP;
	} else {
		snprintf(err, errsz, "net: неверный mode");
		return -1;
	}

	if (b.ip[0] != '\0' && net_addr_pton(AF_INET, b.ip, &a) != 0) {
		snprintf(err, errsz, "net: неверный IP");
		return -1;
	}
	if (im->net.cfg.mode == NET_MGR_MODE_STATIC &&
	    (a.s4_addr[0] | a.s4_addr[1] | a.s4_addr[2] | a.s4_addr[3]) == 0) {
		snprintf(err, errsz, "net: нужен статический IP");
		return -1;
	}
	memcpy(im->net.cfg.ip, a.s4_addr, 4);
	im->net.cfg.prefix = b.prefix;

	if (b.gw[0] != '\0' && net_addr_pton(AF_INET, b.gw, &a) != 0) {
		snprintf(err, errsz, "net: неверный gw");
		return -1;
	}
	memcpy(im->net.cfg.gw, a.s4_addr, 4);

	if (b.dns[0] != '\0' && net_addr_pton(AF_INET, b.dns, &a) != 0) {
		snprintf(err, errsz, "net: неверный dns");
		return -1;
	}
	snprintf(im->net.cfg.dns, sizeof(im->net.cfg.dns), "%s", b.dns);

	if (b.hostname[0] == '\0') {
		snprintf(err, errsz, "net: неверный hostname");
		return -1;
	}
	snprintf(im->net.cfg.hostname, sizeof(im->net.cfg.hostname), "%s",
		 b.hostname);
	im->net.seen = true;
	return 0;
}

struct cfg_top_body {
	int32_t version;
};

static const struct json_obj_descr cfg_top_descr[] = {
	JSON_OBJ_DESCR_PRIM(struct cfg_top_body, version, JSON_TOK_NUMBER),
};

static uint8_t cfg_put_buf[CFG_BODY_MAX] __dtcm_bss_section;

static struct web_post_ctx cfg_put_ctx __dtcm_data_section = {
	.body = cfg_put_buf,
	.body_max = CFG_BODY_MAX,
};

static char cfg_rsp_buf[CFG_BUF_SIZE] __dtcm_bss_section;

static int cfg_put(enum http_transaction_status status,
		   const struct http_request_ctx *request_ctx,
		   struct http_response_ctx *response_ctx)
{
	char err[CFG_ERR_SIZE];
	struct cfg_top_body top = { 0 };
	struct config_net n;
	const char *p;
	int64_t bitmap;

	if (web_post_preamble(&cfg_put_ctx, status, request_ctx)) {
		return 0;
	}
	if (!cfg_put_ctx.authorized) {
		web_error(response_ctx, HTTP_401_UNAUTHORIZED, "Требуется вход");
		return 0;
	}
	if (!cfg_put_ctx.json_ct) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST,
			  "неверный Content-Type");
		return 0;
	}
	if (cfg_put_ctx.overflow) {
		web_error(response_ctx, HTTP_413_PAYLOAD_TOO_LARGE,
			  "тело запроса слишком большое");
		return 0;
	}

	char *body = (char *)cfg_put_ctx.body;
	size_t blen = cfg_put_ctx.body_len;

	/* Верхний уровень — объект, version опционален */
	bitmap = json_obj_parse(body, blen, cfg_top_descr,
				ARRAY_SIZE(cfg_top_descr), &top);
	if (bitmap < 0) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST, "некорректный JSON");
		return 0;
	}
	if ((bitmap & 1) && top.version != 1) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST,
			  "версия не поддерживается");
		return 0;
	}

	memset(&cfg_imp, 0, sizeof(cfg_imp));

	p = cfg_find_key(body, "ports");
	if (p != NULL) {
		const char *after;

		if (*p != '[') {
			web_error(response_ctx, HTTP_400_BAD_REQUEST,
				  "ports: ожидался массив");
			return 0;
		}
		after = cfg_skip_value(p);
		if (after == NULL) {
			web_error(response_ctx, HTTP_400_BAD_REQUEST,
				  "ports: некорректный JSON");
			return 0;
		}
		if (cfg_parse_ports(p, (size_t)(after - p), &cfg_imp, err,
				    sizeof(err)) != 0) {
			web_error(response_ctx, HTTP_400_BAD_REQUEST, err);
			return 0;
		}
	}

	p = cfg_find_key(body, "net");
	if (p != NULL) {
		const char *after;

		if (*p != '{') {
			web_error(response_ctx, HTTP_400_BAD_REQUEST,
				  "net: ожидался объект");
			return 0;
		}
		after = cfg_skip_value(p);
		if (after == NULL) {
			web_error(response_ctx, HTTP_400_BAD_REQUEST,
				  "net: некорректный JSON");
			return 0;
		}
		if (cfg_parse_net(p, (size_t)(after - p), &cfg_imp, err,
				  sizeof(err)) != 0) {
			web_error(response_ctx, HTTP_400_BAD_REQUEST, err);
			return 0;
		}
	}

	if (cfg_imp.order_len == 0 && !cfg_imp.net.seen) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST,
			  "нет ни ports, ни net");
		return 0;
	}

	/* Всё провалидировано: применяем. Отката по ошибке нет —
	 * фиксированный файл импортируется повторно. */
	for (int i = 0; i < cfg_imp.order_len; i++) {
		int pn = cfg_imp.order[i];
		struct config_port cp = { .cfg = cfg_imp.ports[pn - 1].cfg };
		int e = config_apply_port(pn, &cp);

		if (e == -EINVAL) {
			snprintf(err, sizeof(err),
				 "порт %d: неверные параметры", pn);
			web_error(response_ctx, HTTP_400_BAD_REQUEST, err);
			return 0;
		}
		if (e != 0) {
			web_error(response_ctx, HTTP_500_INTERNAL_SERVER_ERROR,
				  "ошибка применения");
			return 0;
		}
	}
	if (cfg_imp.net.seen) {
		int e = config_apply_net(&cfg_imp.net.cfg, 500);

		if (e == -EINVAL) {
			web_error(response_ctx, HTTP_400_BAD_REQUEST,
				  "неверные параметры сети");
			return 0;
		}
		if (e != 0) {
			web_error(response_ctx, HTTP_500_INTERNAL_SERVER_ERROR,
				  "ошибка сохранения");
			return 0;
		}
	}
	LOG_INF("config imported: %d port(s), net %s", cfg_imp.order_len,
		cfg_imp.net.seen ? "да" : "нет");

	(void)config_net_load(&n); /* -ENOENT: в n заводские значения */
	web_json_response(response_ctx, HTTP_200_OK, cfg_rsp_buf,
			  cfg_export(cfg_rsp_buf, sizeof(cfg_rsp_buf), &n));
	return 0;
}

/*
 * Один ресурс на два метода: сервер возвращает первый ресурс с
 * совпавшим путём, второй ресурс с тем же путём не достроить.
 * GET — сервер один раз вызывает с DATA_FINAL; PUT — по фрагментам.
 */
static int cfg_cb(struct http_client_ctx *client,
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
		cfg_get(request_ctx, response_ctx);
	} else {
		cfg_put(status, request_ctx, response_ctx);
	}
	return 0;
}

/* Сервер пишет detail->path_len/holder при запросах (v4.5): не const, в RAM */
static struct http_resource_detail_dynamic cfg_detail __dtcm_data_section = {
	.common = {
		.type = HTTP_RESOURCE_TYPE_DYNAMIC,
		.bitmask_of_supported_http_methods = BIT(HTTP_GET) | BIT(HTTP_PUT),
	},
	.cb = cfg_cb,
	.user_data = &cfg_put_ctx,
};

HTTP_RESOURCE_DEFINE(api_config_resource, moxa_http, "/api/config", &cfg_detail);
