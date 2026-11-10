/*
 * login: пароль на всех shell-консолях (UART + telnet) и, позже, вебе.
 *
 * С момента загрузки все консоли принимают только команду
 * `login <pass>` (CONFIG_SHELL_CMD_ROOT="login", задаётся в ядре shell
 * при инициализации каждой инстанции) и эхо-ят ввод звёздочками
 * (CONFIG_SHELL_START_OBSCURED=y). Один успешный логин на любой консоли
 * разблокирует все консоли до ребута или `logout` — root-команда
 * глобальная, семантика принята (см. AGENTS.md, W0.6).
 *
 * Пароль — SHA-256(salt|pass) через PSA crypto (psa_hash_compute, mbedTLS 4.x:
 * legacy mbedtls_sha256() в нём удалён), соль 16 байт из sys_csrand_get.
 * Пока во flash нет записи moxa/auth, действует CONFIG_MOXA_DEFAULT_PASSWORD
 * (соль новая каждый boot, хэш — в RAM). `passwd <old> <new>` пишет запись
 * во flash; ту же запись потом использует веб-логин (W2).
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/random/random.h>
#include <zephyr/settings/settings.h>
#include <zephyr/shell/shell.h>
#include <zephyr/shell/shell_history.h>
#include <zephyr/sys/iterable_sections.h>

#include <psa/crypto.h>

#include "login.h"

LOG_MODULE_REGISTER(login, LOG_LEVEL_INF);

#define AUTH_KEY      "moxa/auth"
#define AUTH_SALT_LEN 16
#define AUTH_HASH_LEN 32
#define AUTH_PASS_MAX 32

struct moxa_auth {
	uint8_t salt[AUTH_SALT_LEN];
	uint8_t hash[AUTH_HASH_LEN];
};

static struct moxa_auth auth;
static K_MUTEX_DEFINE(auth_lock);
static bool auth_loaded;
static uint32_t failed_attempts;

/* SHA-256(salt|pass) через PSA crypto. 0 — ок, иначе -ENOTSUP. */
static int auth_hash(const uint8_t *salt, const char *pass, size_t pass_len,
		     uint8_t *out)
{
	uint8_t buf[AUTH_SALT_LEN + AUTH_PASS_MAX];
	size_t out_len = AUTH_HASH_LEN;
	psa_status_t status;

	memcpy(buf, salt, AUTH_SALT_LEN);
	memcpy(buf + AUTH_SALT_LEN, pass, pass_len);
	status = psa_hash_compute(PSA_ALG_SHA_256, buf,
				   AUTH_SALT_LEN + pass_len,
				   out, AUTH_HASH_LEN, &out_len);
	return (status == PSA_SUCCESS) ? 0 : -ENOTSUP;
}

/* Ленивая загрузка: settings (FCB) инициализируется в config_init(),
 * первый логин всегда после него. */
static void auth_load(void)
{
	if (settings_load_one(AUTH_KEY, &auth, sizeof(auth)) !=
	    (ssize_t)sizeof(auth)) {
		(void)sys_csrand_get(auth.salt, AUTH_SALT_LEN);
		(void)auth_hash(auth.salt, CONFIG_MOXA_DEFAULT_PASSWORD,
				strlen(CONFIG_MOXA_DEFAULT_PASSWORD), auth.hash);
		LOG_INF("no saved password: default is active, "
			"change it with `passwd <old> <new>`");
	}
}

int moxa_auth_check(const char *pass)
{
	size_t pass_len = strlen(pass);
	uint8_t digest[AUTH_HASH_LEN];
	int err;

	if (pass_len == 0 || pass_len > AUTH_PASS_MAX) {
		return -EINVAL;
	}

	k_mutex_lock(&auth_lock, K_FOREVER);
	if (!auth_loaded) {
		auth_load();
		auth_loaded = true;
	}
	err = auth_hash(auth.salt, pass, pass_len, digest);
	if (err == 0) {
		err = memcmp(digest, auth.hash, AUTH_HASH_LEN) == 0 ? 0 : -EINVAL;
	}
	k_mutex_unlock(&auth_lock);

	return err;
}

int moxa_auth_set(const char *old_pass, const char *new_pass)
{
	size_t new_len = strlen(new_pass);
	struct moxa_auth next;
	int err;

	if (new_len == 0 || new_len > AUTH_PASS_MAX) {
		return -EINVAL;
	}
	if (moxa_auth_check(old_pass) != 0) {
		return -EACCES;
	}

	k_mutex_lock(&auth_lock, K_FOREVER);
	if (!auth_loaded) {
		auth_load();
		auth_loaded = true;
	}
	next = auth;
	(void)sys_csrand_get(next.salt, AUTH_SALT_LEN);
	auth_hash(next.salt, new_pass, new_len, next.hash);
	k_mutex_unlock(&auth_lock);

	/* Копию в RAM обновляем только после успешной записи: до ребута
	 * должна работать новая пароля, а не старая из кэша. */
	err = settings_save_one(AUTH_KEY, &next, sizeof(next));
	if (err == 0) {
		k_mutex_lock(&auth_lock, K_FOREVER);
		auth = next;
		k_mutex_unlock(&auth_lock);
	}
	return err;
}

/* Root-команда глобальная (shell_set_root_cmd действует на все
 * инстанции), поэтому obscure и промпт тоже переключать на всех:
 * иначе разблокированная консоль продолжит показывать промпт login:
 * (и наоборот — заблокированная останется с обычным промптом). */
static void all_shells_obscure_set(bool obscure)
{
	STRUCT_SECTION_FOREACH(shell, sh) {
		shell_obscure_set(sh, obscure);
	}
}

static void all_shells_prompt(const char *prompt)
{
	STRUCT_SECTION_FOREACH(shell, sh) {
		shell_prompt_change(sh, prompt ? prompt : sh->default_prompt);
	}
}

static int cmd_login(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);

	if (moxa_auth_check(argv[1]) != 0) {
		shell_error(sh, "incorrect password");
		/* Как в образце shell_module: с каждой неудачей дольше */
		if (++failed_attempts > 3) {
			k_sleep(K_SECONDS(failed_attempts));
		}
		return -EINVAL;
	}

	failed_attempts = 0;
	if (sh->history != NULL) {
		/* чтобы пароль не остался в истории */
		z_shell_history_purge(sh->history);
	}
	shell_set_root_cmd(NULL);
	all_shells_obscure_set(false);
	all_shells_prompt(NULL);
	shell_print(sh, "login ok");
	return 0;
}

static int cmd_logout(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	shell_set_root_cmd("login");
	all_shells_obscure_set(true);
	all_shells_prompt("login: ");
	return 0;
}

static int cmd_passwd(const struct shell *sh, size_t argc, char **argv)
{
	int err;

	ARG_UNUSED(argc);

	err = moxa_auth_set(argv[1], argv[2]);
	if (err == -EACCES) {
		shell_error(sh, "incorrect current password");
	} else if (err == -EINVAL) {
		shell_error(sh, "new password must be 1..%d chars",
			    AUTH_PASS_MAX);
	} else if (err != 0) {
		shell_error(sh, "failed to save password (%d)", err);
	} else {
		shell_print(sh, "password changed");
	}
	return err;
}

SHELL_CMD_ARG_REGISTER(login, NULL, "<password> - разблокировать все консоли",
		       cmd_login, 2, 0);
SHELL_CMD_ARG_REGISTER(logout, NULL, "снова заблокировать все консоли",
		       cmd_logout, 1, 0);
SHELL_CMD_ARG_REGISTER(passwd, NULL, "<old> <new> - сменить пароль",
		       cmd_passwd, 3, 0);
