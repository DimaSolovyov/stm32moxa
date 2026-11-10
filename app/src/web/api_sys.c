/*
 * web: REST системы (W2): /api/login, /api/logout, /api/password,
 * /api/system/reboot, /api/system/factory-reset.
 *
 * Логин — по moxa_auth_check (тот же пароль, что на shell-консолях).
 * Reboot/factory-reset — через общий отложенный work (0.5 с, чтобы
 * ответ 202 успел улететь до рестарта).
 *
 * Формат ответов — как в web/src/api/mock.js.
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
#include <zephyr/sys/reboot.h>

#include "config.h"
#include "login.h"
#include "web.h"

LOG_MODULE_REGISTER(web_api_sys, LOG_LEVEL_INF);

/* ------------------------------------------------------------------ */
/* Перезагрузка (reboot + factory-reset)                               */
/* ------------------------------------------------------------------ */

static void reboot_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);
	sys_reboot(SYS_REBOOT_WARM);
}
K_WORK_DELAYABLE_DEFINE(web_reboot_work, reboot_work_fn);

static int reboot_cb(struct http_client_ctx *client,
		     enum http_transaction_status status,
		     const struct http_request_ctx *request_ctx,
		     struct http_response_ctx *response_ctx,
		     void *user_data)
{
	struct web_post_ctx *c = user_data;

	ARG_UNUSED(client);

	if (web_post_preamble(c, status, request_ctx)) {
		return 0;
	}
	if (!c->authorized) {
		web_error(response_ctx, HTTP_401_UNAUTHORIZED, "Требуется вход");
		return 0;
	}
	if (!c->json_ct) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST,
			  "неверный Content-Type");
		return 0;
	}

	k_work_schedule(&web_reboot_work, K_MSEC(500));
	response_ctx->status = HTTP_202_ACCEPTED;
	response_ctx->final_chunk = true;
	return 0;
}

static struct web_post_ctx reboot_ctx __dtcm_bss_section;

/* Сервер пишет detail->path_len/holder при запросах (v4.5): не const, в RAM */
static struct http_resource_detail_dynamic reboot_detail __dtcm_data_section = {
	.common = {
		.type = HTTP_RESOURCE_TYPE_DYNAMIC,
		.bitmask_of_supported_http_methods = BIT(HTTP_POST),
	},
	.cb = reboot_cb,
	.user_data = &reboot_ctx,
};

HTTP_RESOURCE_DEFINE(api_system_reboot_resource, moxa_http, "/api/system/reboot", &reboot_detail);

static int factory_reset_cb(struct http_client_ctx *client,
			    enum http_transaction_status status,
			    const struct http_request_ctx *request_ctx,
			    struct http_response_ctx *response_ctx,
			    void *user_data)
{
	struct web_post_ctx *c = user_data;

	ARG_UNUSED(client);

	if (web_post_preamble(c, status, request_ctx)) {
		return 0;
	}
	if (!c->authorized) {
		web_error(response_ctx, HTTP_401_UNAUTHORIZED, "Требуется вход");
		return 0;
	}
	if (!c->json_ct) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST,
			  "неверный Content-Type");
		return 0;
	}

	(void)config_factory_reset();
	LOG_WRN("factory reset requested");
	k_work_schedule(&web_reboot_work, K_MSEC(500));
	response_ctx->status = HTTP_202_ACCEPTED;
	response_ctx->final_chunk = true;
	return 0;
}

static struct web_post_ctx factory_ctx __dtcm_bss_section;

static struct http_resource_detail_dynamic factory_detail __dtcm_data_section = {
	.common = {
		.type = HTTP_RESOURCE_TYPE_DYNAMIC,
		.bitmask_of_supported_http_methods = BIT(HTTP_POST),
	},
	.cb = factory_reset_cb,
	.user_data = &factory_ctx,
};

HTTP_RESOURCE_DEFINE(api_system_factory_reset_resource, moxa_http, "/api/system/factory-reset", &factory_detail);

/* ------------------------------------------------------------------ */
/* POST /api/login                                                     */
/* ------------------------------------------------------------------ */

static uint8_t login_buf[WEB_BODY_MAX] __dtcm_bss_section;

static struct web_post_ctx login_ctx __dtcm_data_section = {
	.body = login_buf,
	.body_max = WEB_BODY_MAX,
};

/*
 * Заголовок Set-Cookie обязателен static: сервер читает
 * response_ctx->headers уже после возврата колбэка (ответ уходит
 * синхронно, но в мёртвом кадре стека) — локальная переменная
 * превращается в dangling-указатель. Одновременный клиент на
 * ресурсе исключён (holder), гонки нет.
 */
static struct http_header login_hdr = { .name = "Set-Cookie" };

static int login_cb(struct http_client_ctx *client,
		    enum http_transaction_status status,
		    const struct http_request_ctx *request_ctx,
		    struct http_response_ctx *response_ctx,
		    void *user_data)
{
	struct web_post_ctx *c = user_data;

	ARG_UNUSED(client);
	ARG_UNUSED(request_ctx);

	if (web_post_preamble(c, status, request_ctx)) {
		return 0;
	}
	if (c->overflow) {
		web_error(response_ctx, HTTP_413_PAYLOAD_TOO_LARGE,
			  "тело запроса слишком большое");
		return 0;
	}
	if (!c->json_ct) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST,
			  "неверный Content-Type");
		return 0;
	}

	const char *cookie;
	int err = web_api_login((char *)c->body, c->body_len, &cookie);

	if (err == -EACCES) {
		web_error(response_ctx, HTTP_401_UNAUTHORIZED,
			  "неверный логин или пароль");
		return 0;
	}
	if (err == -EAGAIN) {
		web_error(response_ctx, HTTP_429_TOO_MANY_REQUESTS,
			  "слишком много попыток");
		return 0;
	}
	if (err != 0) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST,
			  "некорректный запрос");
		return 0;
	}

	login_hdr.value = cookie;

	response_ctx->status = HTTP_204_NO_CONTENT;
	response_ctx->headers = &login_hdr;
	response_ctx->header_count = 1;
	response_ctx->final_chunk = true;
	return 0;
}

static struct http_resource_detail_dynamic login_detail __dtcm_data_section = {
	.common = {
		.type = HTTP_RESOURCE_TYPE_DYNAMIC,
		.bitmask_of_supported_http_methods = BIT(HTTP_POST),
	},
	.cb = login_cb,
	.user_data = &login_ctx,
};

HTTP_RESOURCE_DEFINE(api_login_resource, moxa_http, "/api/login", &login_detail);

/* ------------------------------------------------------------------ */
/* POST /api/logout                                                    */
/* ------------------------------------------------------------------ */

static struct web_post_ctx logout_ctx __dtcm_bss_section;

static int logout_cb(struct http_client_ctx *client,
		     enum http_transaction_status status,
		     const struct http_request_ctx *request_ctx,
		     struct http_response_ctx *response_ctx,
		     void *user_data)
{
	struct web_post_ctx *c = user_data;

	ARG_UNUSED(client);

	if (web_post_preamble(c, status, request_ctx)) {
		return 0;
	}
	if (!c->authorized) {
		web_error(response_ctx, HTTP_401_UNAUTHORIZED, "Требуется вход");
		return 0;
	}
	if (!c->json_ct) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST,
			  "неверный Content-Type");
		return 0;
	}

	web_session_logout(request_ctx);

	static const struct http_header hdr = {
		.name = "Set-Cookie",
		.value = "sid=; HttpOnly; SameSite=Strict; Path=/; Max-Age=0",
	};

	response_ctx->status = HTTP_204_NO_CONTENT;
	response_ctx->headers = &hdr;
	response_ctx->header_count = 1;
	response_ctx->final_chunk = true;
	return 0;
}

static struct http_resource_detail_dynamic logout_detail __dtcm_data_section = {
	.common = {
		.type = HTTP_RESOURCE_TYPE_DYNAMIC,
		.bitmask_of_supported_http_methods = BIT(HTTP_POST),
	},
	.cb = logout_cb,
	.user_data = &logout_ctx,
};

HTTP_RESOURCE_DEFINE(api_logout_resource, moxa_http, "/api/logout", &logout_detail);

/* ------------------------------------------------------------------ */
/* PUT /api/password                                                   */
/* ------------------------------------------------------------------ */

struct pw_body {
	char old[33];
	char new[33];
};

static const struct json_obj_descr pw_descr[] = {
	JSON_OBJ_DESCR_PRIM(struct pw_body, old, JSON_TOK_STRING_BUF),
	JSON_OBJ_DESCR_PRIM(struct pw_body, new, JSON_TOK_STRING_BUF),
};

static uint8_t pw_buf[WEB_BODY_MAX] __dtcm_bss_section;

static struct web_post_ctx pw_ctx __dtcm_data_section = {
	.body = pw_buf,
	.body_max = WEB_BODY_MAX,
};

static int password_cb(struct http_client_ctx *client,
		       enum http_transaction_status status,
		       const struct http_request_ctx *request_ctx,
		       struct http_response_ctx *response_ctx,
		       void *user_data)
{
	struct web_post_ctx *c = user_data;

	ARG_UNUSED(client);
	ARG_UNUSED(request_ctx);

	if (web_post_preamble(c, status, request_ctx)) {
		return 0;
	}
	if (!c->authorized) {
		web_error(response_ctx, HTTP_401_UNAUTHORIZED, "Требуется вход");
		return 0;
	}
	if (!c->json_ct) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST,
			  "неверный Content-Type");
		return 0;
	}
	if (c->overflow) {
		web_error(response_ctx, HTTP_413_PAYLOAD_TOO_LARGE,
			  "тело запроса слишком большое");
		return 0;
	}

	struct pw_body b = { 0 };
	int64_t bitmap;

	bitmap = json_obj_parse((char *)c->body, c->body_len, pw_descr,
				ARRAY_SIZE(pw_descr), &b);
	if (bitmap < 0) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST, "некорректный JSON");
		return 0;
	}
	if (bitmap != (((int64_t)1 << ARRAY_SIZE(pw_descr)) - 1)) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST, "не хватает полей");
		return 0;
	}

	int err = moxa_auth_set(b.old, b.new);

	if (err == -EACCES) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST,
			  "неверный текущий пароль");
		return 0;
	}
	if (err == -EINVAL) {
		web_error(response_ctx, HTTP_400_BAD_REQUEST,
			  "неверный новый пароль");
		return 0;
	}
	if (err != 0) {
		web_error(response_ctx, HTTP_500_INTERNAL_SERVER_ERROR,
			  "ошибка сохранения");
		return 0;
	}
	LOG_INF("password changed");

	web_no_content(response_ctx);
	return 0;
}

static struct http_resource_detail_dynamic pw_detail __dtcm_data_section = {
	.common = {
		.type = HTTP_RESOURCE_TYPE_DYNAMIC,
		.bitmask_of_supported_http_methods = BIT(HTTP_PUT),
	},
	.cb = password_cb,
	.user_data = &pw_ctx,
};

HTTP_RESOURCE_DEFINE(api_password_resource, moxa_http, "/api/password", &pw_detail);
