/*
 * web: сессии и /api/login (W2).
 *
 * Сессия — случайный токен 128 бит в cookie "sid": до 4 сессий,
 * 30 минут простоя, без блокировок (таблицу трогает только поток
 * HTTP-сервера). После неудачного входа — пауза 1 с (429).
 *
 * Заголовки Cookie и Content-Type регистрируются для захвата здесь:
 * секция http_header_name глобальна, достаточно одной регистрации.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include <zephyr/data/json.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/http/server.h>
#include <zephyr/random/random.h>

#include "login.h"
#include "web.h"

LOG_MODULE_REGISTER(web_auth, LOG_LEVEL_INF);

HTTP_SERVER_REGISTER_HEADER_CAPTURE(web_capture_cookie, "cookie");
HTTP_SERVER_REGISTER_HEADER_CAPTURE(web_capture_content_type, "content-type");

#define WEB_SESSIONS          4
#define WEB_TOKEN_LEN         16
#define WEB_SESSION_IDLE_MS   (30 * 60 * 1000)
#define WEB_LOGIN_FAIL_DELAY_MS 1000

struct web_session {
	uint8_t token[WEB_TOKEN_LEN];
	int64_t last_used;
	bool used;
};

static struct web_session sessions[WEB_SESSIONS] __dtcm_bss_section;
static int64_t login_last_fail;

/* ------------------------------------------------------------------ */
/* Захваченные заголовки                                               */
/* ------------------------------------------------------------------ */

static const char *find_header(const struct http_request_ctx *request,
			       const char *name)
{
	if (request->headers == NULL) {
		return NULL;
	}
	for (size_t i = 0; i < request->header_count; i++) {
		const struct http_header *h = &request->headers[i];

		if (strcasecmp(h->name, name) == 0) {
			return h->value;
		}
	}
	return NULL;
}

bool web_json_content_type(const struct http_request_ctx *request)
{
	const char *ct = find_header(request, "content-type");

	if (ct == NULL) {
		return false;
	}
	/* application/json, application/json; charset=utf-8 и т.п. */
	return strncasecmp(ct, "application/json",
			   sizeof("application/json") - 1) == 0;
}

/* ------------------------------------------------------------------ */
/* Сессии                                                              */
/* ------------------------------------------------------------------ */

static int hexval(char c)
{
	if (c >= '0' && c <= '9') {
		return c - '0';
	}
	if (c >= 'a' && c <= 'f') {
		return c - 'a' + 10;
	}
	if (c >= 'A' && c <= 'F') {
		return c - 'A' + 10;
	}
	return -1;
}

/* value: "sid=<32 hex>[; ...]". 0 — токен найден. */
static int cookie_get_sid(const char *val, uint8_t *tok)
{
	const char *p = val;

	memset(tok, 0, WEB_TOKEN_LEN);
	while ((p = strstr(p, "sid=")) != NULL) {
		if (p != val && p[-1] != ';') {
			/* не поле "sid", а хвост другого имени */
			p += 4;
			continue;
		}
		const char *q = p + 4;
		bool ok = true;

		for (size_t i = 0; i < WEB_TOKEN_LEN * 2; i++) {
			int h = hexval(q[i]);

			if (h < 0) {
				ok = false;
				break;
			}
			tok[i / 2] = (uint8_t)((tok[i / 2] << 4) | h);
		}
		if (!ok) {
			return -1;
		}
		/* токен должен заканчиваться ";" или концом строки */
		if (q[WEB_TOKEN_LEN * 2] != ';' && q[WEB_TOKEN_LEN * 2] != '\0') {
			return -1;
		}
		return 0;
	}
	return -1;
}

int web_session_check(const struct http_request_ctx *request)
{
	uint8_t tok[WEB_TOKEN_LEN];
	const char *val = find_header(request, "cookie");

	if (val == NULL || cookie_get_sid(val, tok) != 0) {
		return 0;
	}
	int64_t now = k_uptime_get();

	for (size_t i = 0; i < ARRAY_SIZE(sessions); i++) {
		struct web_session *se = &sessions[i];

		if (!se->used || memcmp(se->token, tok, WEB_TOKEN_LEN) != 0) {
			continue;
		}
		if (now - se->last_used > WEB_SESSION_IDLE_MS) {
			se->used = false;
			return 0;
		}
		se->last_used = now;
		return 1;
	}
	return 0;
}

void web_session_logout(const struct http_request_ctx *request)
{
	uint8_t tok[WEB_TOKEN_LEN];
	const char *val = find_header(request, "cookie");

	if (val == NULL || cookie_get_sid(val, tok) != 0) {
		return;
	}
	for (size_t i = 0; i < ARRAY_SIZE(sessions); i++) {
		if (sessions[i].used &&
		    memcmp(sessions[i].token, tok, WEB_TOKEN_LEN) == 0) {
			sessions[i].used = false;
		}
	}
}

static char cookie_buf[sizeof("sid=") + WEB_TOKEN_LEN * 2 +
		       sizeof("; HttpOnly; SameSite=Strict; Path=/")];

int web_session_new(const char **cookie)
{
	size_t slot = 0;
	int64_t oldest = INT64_MAX;
	int n;

	/* Свободное место, иначе вытеснить самую старую. */
	for (size_t i = 0; i < ARRAY_SIZE(sessions); i++) {
		if (!sessions[i].used) {
			slot = i;
			break;
		}
		if (sessions[i].last_used < oldest) {
			oldest = sessions[i].last_used;
			slot = i;
		}
	}
	sys_csrand_get(sessions[slot].token, WEB_TOKEN_LEN);
	sessions[slot].last_used = k_uptime_get();
	sessions[slot].used = true;
	login_last_fail = 0;

	n = snprintf(cookie_buf, sizeof(cookie_buf), "sid=");
	for (int i = 0; i < WEB_TOKEN_LEN; i++) {
		n += snprintf(cookie_buf + n, sizeof(cookie_buf) - (size_t)n,
			      "%02x", sessions[slot].token[i]);
	}
	n += snprintf(cookie_buf + n, sizeof(cookie_buf) - (size_t)n,
		      "; HttpOnly; SameSite=Strict; Path=/");
	*cookie = cookie_buf;
	return 0;
}

/* ------------------------------------------------------------------ */
/* POST /api/login                                                     */
/* ------------------------------------------------------------------ */

struct login_body {
	char user[32];
	char pass[33];
};

static const struct json_obj_descr login_descr[] = {
	JSON_OBJ_DESCR_PRIM(struct login_body, user, JSON_TOK_STRING_BUF),
	JSON_OBJ_DESCR_PRIM(struct login_body, pass, JSON_TOK_STRING_BUF),
};

int web_api_login(char *body, size_t len, const char **cookie)
{
	struct login_body b = { 0 };
	int64_t bitmap;
	int64_t now;

	if (len == 0 || len > WEB_BODY_MAX) {
		return -ENOSPC;
	}
	bitmap = json_obj_parse(body, len, login_descr,
				ARRAY_SIZE(login_descr), &b);
	if (bitmap < 0 ||
	    bitmap != ((int64_t)1 << ARRAY_SIZE(login_descr)) - 1) {
		return -EINVAL;
	}
	if (b.user[0] == '\0' || b.pass[0] == '\0') {
		return -EINVAL;
	}

	now = k_uptime_get();
	if (login_last_fail != 0 &&
	    now - login_last_fail < WEB_LOGIN_FAIL_DELAY_MS) {
		return -EAGAIN;
	}
	if (moxa_auth_check(b.pass) != 0) {
		login_last_fail = now;
		LOG_INF("login failed");
		return -EACCES;
	}
	LOG_INF("login ok");
	return web_session_new(cookie);
}
