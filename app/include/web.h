/*
 * web: веб-интерфейс (REST API, W2). Общие объявления для http_srv.c,
 * auth.c, api_*.c.
 *
 * HTTP-сервер обрабатывает всех клиентов в одном потоке, а каждый
 * динамический ресурс удерживается (holder) на время запроса, поэтому
 * per-resource user_data не читается/пишется конкурентно. ВАЖНО: тело
 * ответа сервер отправляет ПОСЛЕ возврата колбэка (http1_dynamic_response
 * вызывается в dynamic_*_req сразу за cb), поэтому buf в rsp->body должен
 * жить дольше колбэка: только static-буферы, локальный стек — нельзя.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef MOXA_WEB_H_
#define MOXA_WEB_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/net/http/server.h>
/* HTTP_RESOURCE_DEFINE живёт в service.h, server.h его не включает (v4.5) */
#include <zephyr/net/http/service.h>
#include <zephyr/linker/section_tags.h>

#include "uart_port.h"

/* HTTP-порт веб-интерфейса (только чтение, "web_port" в /api/net). */
#define MOXA_WEB_HTTP_PORT 80

/* Максимальный размер тела запроса; больше -> 413. */
#define WEB_BODY_MAX 256

/*
 * Сессии: случайный токен 128 бит в cookie "sid", до 4 сессий,
 * 30 минут простоя. Таблицу трогает только поток HTTP-сервера,
 * блокировок нет.
 */

/* 1 — запрос несёт действующую сессию, 0 — нет/недействительна. */
int web_session_check(const struct http_request_ctx *request);

/* Уничтожить сессию (logout). Если сессии нет — ничего не делает. */
void web_session_logout(const struct http_request_ctx *request);

/*
 * Создать сессию. @p cookie получает значение заголовка Set-Cookie
 * (static-буфер, действует до следующего вызова). 0 — ок.
 */
int web_session_new(const char **cookie);

/*
 * POST /api/login. Тело {"user":"...","pass":"..."} (не-const буфер).
 * 0 — ок, *cookie = значение Set-Cookie; -EACCES — неверный пароль;
 * -EINVAL — некорректный запрос; -EAGAIN — пауза после неудачи (429).
 */
int web_api_login(char *body, size_t len, const char **cookie);

/*
 * true — у запроса Content-Type: application/json. Защита от CSRF:
 * изменяющие запросы принимаются только с этим типом.
 */
bool web_json_content_type(const struct http_request_ctx *request);

/*
 * Общие конверсии строк JSON в enum параметров порта (api_ports.c,
 * api_config.c). -1 — неизвестная строка.
 */
static inline int web_parity_from_str(const char *s)
{
	if (strcmp(s, "N") == 0) {
		return LC_PARITY_NONE;
	}
	if (strcmp(s, "E") == 0) {
		return LC_PARITY_EVEN;
	}
	if (strcmp(s, "O") == 0) {
		return LC_PARITY_ODD;
	}
	return -1;
}

static inline int web_stop_from_str(const char *s)
{
	if (strcmp(s, "1") == 0) {
		return LC_STOP_1;
	}
	if (strcmp(s, "1.5") == 0) {
		return LC_STOP_1_5;
	}
	if (strcmp(s, "2") == 0) {
		return LC_STOP_2;
	}
	return -1;
}

/* IPv4 -> "a.b.c.d". */
static inline void web_ip4_str(const uint8_t ip[4], char *buf, size_t size)
{
	(void)snprintf(buf, size, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
}

/*
 * Контекст POST/PUT-ресурса (per-resource user_data). Тело приходит
 * фрагментами, а заголовки запроса доступны только в первом колбэке,
 * поэтому решение об авторизации кэшируется в первом.
 *
 * Буфер — static на ресурс, передаётся указателем: ресурс с большим
 * телом (например /api/config) приводит свой. body = NULL и
 * body_max = 0 — тело не используется (эндпоинт принимает только {}),
 * преамбула такое состояние допускает.
 */
struct web_post_ctx {
	uint8_t *body;
	size_t body_max;
	size_t body_len;
	bool seen;      /* первый колбэк обработан */
	bool authorized; /* сессия действующая */
	bool json_ct;    /* Content-Type: application/json */
	bool overflow;   /* тело больше body_max */
};

/* Первый колбэк: запомнить авторизацию и content-type. */
static inline void web_post_begin(struct web_post_ctx *c,
				  const struct http_request_ctx *request)
{
	c->authorized = web_session_check(request);
	c->json_ct = web_json_content_type(request);
	c->overflow = false;
}

/* Фрагмент тела (может быть пустым). */
static inline void web_post_append(struct web_post_ctx *c, const uint8_t *data,
				   size_t len)
{
	if (c->overflow || data == NULL || len == 0) {
		return;
	}
	if (c->body_len + len > c->body_max) {
		c->overflow = true;
		return;
	}
	memcpy(c->body + c->body_len, data, len);
	c->body_len += len;
}

/*
 * TRANSACTION_COMPLETE/ABORTED. Указатель на буфер обнулению не
 * подвергается — следующий запрос должен писать в тот же буфер.
 */
static inline void web_post_reset(struct web_post_ctx *c)
{
	uint8_t *body = c->body;
	size_t body_max = c->body_max;

	memset(c, 0, sizeof(*c));
	c->body = body;
	c->body_max = body_max;
}

/*
 * Преамбула обработчика POST/PUT. 1 — колбэк завершён (сброс контекста
 * или промежуточный фрагмент), обработчик должен вернуть 0; 0 — тело
 * получено целиком, можно отвечать.
 */
static inline int web_post_preamble(struct web_post_ctx *c,
				    enum http_transaction_status status,
				    const struct http_request_ctx *request)
{
	if (status == HTTP_SERVER_TRANSACTION_COMPLETE ||
	    status == HTTP_SERVER_TRANSACTION_ABORTED) {
		web_post_reset(c);
		return 1;
	}
	if (!c->seen) {
		c->seen = true;
		web_post_begin(c, request);
	}
	web_post_append(c, request->data, request->data_len);
	return status != HTTP_SERVER_REQUEST_DATA_FINAL;
}

/*
 * Ответы. Тело отправляется синхронно сразу после колбэка, поэтому
 * static-буфер для него безопасен.
 */
static inline void web_json_response(struct http_response_ctx *rsp, int status,
				     const char *body, size_t len)
{
	static const struct http_header hdr = {
		.name = "Content-Type", .value = "application/json",
	};

	rsp->status = (enum http_status)status;
	rsp->headers = &hdr;
	rsp->header_count = 1;
	rsp->body = (const uint8_t *)body;
	rsp->body_len = len;
	rsp->final_chunk = true;
}

static inline void web_error(struct http_response_ctx *rsp, int status,
			     const char *msg)
{
	static char buf[64];
	int len = snprintf(buf, sizeof(buf), "{\"error\":\"%s\"}", msg);

	if (len < 0) {
		len = 0;
	}
	web_json_response(rsp, status, buf, (size_t)len);
}

static inline void web_no_content(struct http_response_ctx *rsp)
{
	rsp->status = HTTP_204_NO_CONTENT;
	rsp->final_chunk = true;
}

#endif /* MOXA_WEB_H_ */
