/*
 * config: единственная точка для всех настроек (W0.3) и слой сервисов
 * «применить настройку» (W0.4).
 *
 * Хранение — подсистема settings (FCB-бэкенд), раздел
 * zephyr,settings-partition. Ключи: moxa/port/<n>, moxa/net;
 * moxa/auth ведёт login.c.
 *
 * Shell: config show|save|reset.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/hostname.h>
#include <zephyr/net/net_ip.h>
#include <zephyr/settings/settings.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/reboot.h>

#include "bridge.h"
#include "config.h"
#include "net_mgr.h"
#include "uart_port.h"

LOG_MODULE_REGISTER(config, LOG_LEVEL_INF);

#define NET_KEY "moxa/net"

/* Заводские сетевые настройки из devicetree (moxa,net-config). */
#define NET_CFG_DT DT_COMPAT_GET_ANY_STATUS_OKAY(moxa_net_config)
#if DT_NODE_EXISTS(NET_CFG_DT)
static const uint8_t dt_cfg_ip[4] = DT_PROP(NET_CFG_DT, ip);
static const uint8_t dt_cfg_prefix = DT_PROP(NET_CFG_DT, prefix);
#if DT_NODE_HAS_PROP(NET_CFG_DT, gateway)
static const uint8_t dt_cfg_gw[4] = DT_PROP(NET_CFG_DT, gateway);
#else
static const uint8_t dt_cfg_gw[4] = { 0 };
#endif
#define FACTORY_MODE (DT_PROP(NET_CFG_DT, mode) == 1 ? \
		      NET_MGR_MODE_STATIC : NET_MGR_MODE_DHCP)
#else
static const uint8_t dt_cfg_ip[4] = { 0 };
static const uint8_t dt_cfg_prefix = 24;
static const uint8_t dt_cfg_gw[4] = { 0 };
#define FACTORY_MODE NET_MGR_MODE_DHCP
#endif

int config_init(void)
{
	int err = settings_subsys_init();

	if (err != 0) {
		LOG_WRN("settings init failed (%d): config not persistent", err);
	}
	return err;
}

/* --- Порты ----------------------------------------------------------------- */

bool config_port_cfg_valid(const struct line_cfg *c)
{
	return c->baud != 0 && c->baud <= 921600 &&
	       (c->data_bits == 7 || c->data_bits == 8) &&
	       c->parity <= LC_PARITY_EVEN &&
	       c->stop_bits <= LC_STOP_2 &&
	       c->flow <= LC_FLOW_XONXOFF;
}

static void port_factory(struct config_port *p)
{
	p->cfg.baud = CONFIG_MOXA_DEFAULT_BAUD;
	p->cfg.data_bits = 8;
	p->cfg.parity = LC_PARITY_NONE;
	p->cfg.stop_bits = LC_STOP_1;
	p->cfg.flow = LC_FLOW_NONE;
}

/* Ключ "moxa/port/<n>", n = 1..8: до 12 символов + NUL */
#define PORT_KEY_BUF_SIZE 16
static void port_key(int n, char *buf)
{
	snprintf(buf, PORT_KEY_BUF_SIZE, "moxa/port/%u", (unsigned char)n);
}

int config_port_load(int n, struct config_port *out)
{
	char key[PORT_KEY_BUF_SIZE];

	if (n < 1 || n > uart_port_count() || out == NULL) {
		return -EINVAL;
	}
	port_key(n, key);
	if (settings_load_one(key, out, sizeof(*out)) == (ssize_t)sizeof(*out) &&
	    config_port_cfg_valid(&out->cfg)) {
		return 0;
	}
	port_factory(out);
	return -ENOENT;
}

int config_port_save(int n, const struct config_port *p)
{
	char key[PORT_KEY_BUF_SIZE];

	if (n < 1 || n > uart_port_count() || p == NULL) {
		return -EINVAL;
	}
	if (!config_port_cfg_valid(&p->cfg)) {
		return -EINVAL;
	}
	port_key(n, key);
	return settings_save_one(key, p, sizeof(*p));
}

int config_port_reset(int n)
{
	char key[PORT_KEY_BUF_SIZE];

	if (n < 1 || n > uart_port_count()) {
		return -EINVAL;
	}
	port_key(n, key);
	return settings_delete(key);
}

/* --- Сеть -------------------------------------------------------------------- */

static void net_factory(struct config_net *n)
{
	memset(n, 0, sizeof(*n));
	if (FACTORY_MODE == NET_MGR_MODE_STATIC) {
		n->mode = NET_MGR_MODE_STATIC;
		memcpy(n->ip, dt_cfg_ip, 4);
		n->prefix = dt_cfg_prefix;
		memcpy(n->gw, dt_cfg_gw, 4);
		/* DNS по умолчанию = шлюз */
		if (dt_cfg_gw[0] | dt_cfg_gw[1] | dt_cfg_gw[2] | dt_cfg_gw[3]) {
			snprintf(n->dns, sizeof(n->dns), "%u.%u.%u.%u",
				 dt_cfg_gw[0], dt_cfg_gw[1],
				 dt_cfg_gw[2], dt_cfg_gw[3]);
		}
	}
	snprintf(n->hostname, sizeof(n->hostname), "%s", CONFIG_NET_HOSTNAME);
}

static bool net_cfg_valid(const struct config_net *n)
{
	struct in_addr a;

	if (n->mode > NET_MGR_MODE_STATIC) {
		return false;
	}
	if (n->mode == NET_MGR_MODE_STATIC) {
		if (n->prefix < 1 || n->prefix > 32) {
			return false;
		}
		if (n->ip[0] == 0 && n->ip[1] == 0 &&
		    n->ip[2] == 0 && n->ip[3] == 0) {
			return false;
		}
	}
	if (n->dns[0] != '\0' && net_addr_pton(AF_INET, n->dns, &a) != 0) {
		return false;
	}
	return true;
}

int config_net_load(struct config_net *out)
{
	if (out == NULL) {
		return -EINVAL;
	}
	if (settings_load_one(NET_KEY, out, sizeof(*out)) == (ssize_t)sizeof(*out) &&
	    net_cfg_valid(out)) {
		return 0;
	}
	net_factory(out);
	return -ENOENT;
}

int config_net_save(const struct config_net *n)
{
	if (n == NULL || !net_cfg_valid(n)) {
		return -EINVAL;
	}
	return settings_save_one(NET_KEY, n, sizeof(*n));
}

int config_net_reset(void)
{
	return settings_delete(NET_KEY);
}

/* --- Применение ---------------------------------------------------------------- */

int config_apply_port(int n, const struct config_port *p)
{
	int idx;
	int err;

	if (n < 1 || n > uart_port_count() || p == NULL) {
		return -EINVAL;
	}
	if (!config_port_cfg_valid(&p->cfg)) {
		return -EINVAL;
	}

	idx = n - 1;
	bridge_pause(idx, true);
	bridge_client_kick(idx);
	/* Поток порта закрывает клиента в своём цикле (до ~POLL_IDLE_MS),
	 * при RFC2217 ещё и восстанавливает сохранённую настройку; ждём,
	 * чтобы реконфигурация UART не пересекалась с client_close.
	 * Таймаут 200 мс: в худшем случае поведение как до этой правки.
	 */
	for (int i = 0; i < 100 &&
		     bridge_client_info(idx, NULL, NULL, NULL) == 0; i++) {
		k_sleep(K_MSEC(2));
	}
	err = uart_port_configure(idx, &p->cfg);
	bridge_pause(idx, false);
	if (err != 0) {
		LOG_ERR("port %d: apply failed (%d)", n, err);
		return err;
	}
	err = config_port_save(n, p);
	if (err != 0) {
		LOG_ERR("port %d: settings save failed (%d)", n, err);
	}
	return err;
}

static K_MUTEX_DEFINE(net_apply_lock);
static struct config_net net_apply_cfg;

static void net_apply_work_fn(struct k_work *work)
{
	struct config_net n;
	struct net_mgr_cfg m;

	ARG_UNUSED(work);

	k_mutex_lock(&net_apply_lock, K_FOREVER);
	n = net_apply_cfg;
	k_mutex_unlock(&net_apply_lock);

	config_net_to_mgr(&n, &m);
	if (net_mgr_apply(&m) != 0) {
		LOG_ERR("net: apply failed");
	}
	if (n.hostname[0] != '\0') {
		if (net_hostname_set(n.hostname, strlen(n.hostname)) != 0) {
			LOG_WRN("net: failed to set hostname %s", n.hostname);
		}
	}
}
K_WORK_DELAYABLE_DEFINE(net_apply_work, net_apply_work_fn);

int config_net_apply(const struct config_net *n, int32_t delay_ms)
{
	if (n == NULL || !net_cfg_valid(n)) {
		return -EINVAL;
	}
	k_mutex_lock(&net_apply_lock, K_FOREVER);
	net_apply_cfg = *n;
	k_mutex_unlock(&net_apply_lock);
	(void)k_work_schedule(&net_apply_work, K_MSEC(MAX(delay_ms, 0)));
	return 0;
}

int config_apply_net(const struct config_net *n, int32_t delay_ms)
{
	int err = config_net_save(n);

	if (err != 0) {
		return err;
	}
	return config_net_apply(n, delay_ms);
}

int config_factory_reset(void)
{
	for (int n = 1; n <= uart_port_count(); n++) {
		char key[PORT_KEY_BUF_SIZE];

		port_key(n, key);
		(void)settings_delete(key);
	}
	(void)settings_delete(NET_KEY);
	(void)settings_delete("moxa/auth");
	return 0;
}

/* --- Shell --------------------------------------------------------------------- */

static int cmd_config_show(const struct shell *sh, size_t argc, char **argv)
{
	struct config_net n;
	bool saved;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	saved = config_net_load(&n) == 0;
	if (n.mode == NET_MGR_MODE_STATIC) {
		shell_print(sh, "net%s: static %u.%u.%u.%u/%u gw %u.%u.%u.%u",
			    saved ? "" : " (factory)",
			    n.ip[0], n.ip[1], n.ip[2], n.ip[3], n.prefix,
			    n.gw[0], n.gw[1], n.gw[2], n.gw[3]);
	} else {
		shell_print(sh, "net%s: dhcp", saved ? "" : " (factory)");
	}
	if (n.dns[0] != '\0') {
		shell_print(sh, "  dns       %s", n.dns);
	}
	if (n.hostname[0] != '\0') {
		shell_print(sh, "  hostname  %s", n.hostname);
	}

	for (int i = 0; i < uart_port_count(); i++) {
		struct line_cfg cfg;
		char fmt[8];

		uart_port_get_cfg(i, &cfg);
		line_cfg_format(&cfg, fmt, sizeof(fmt));
		shell_print(sh, "port %d (%s): %u %s", i + 1, uart_port_name(i),
			    cfg.baud, fmt);
	}
	return 0;
}

static int cmd_config_save(const struct shell *sh, size_t argc, char **argv)
{
	int err = 0;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	/* Порты: текущее состояние (config_apply_port уже сохраняет
	 * при каждом изменении, это страховка)
	 */
	for (int i = 0; i < uart_port_count(); i++) {
		struct config_port p;

		uart_port_get_cfg(i, &p.cfg);
		if (config_port_save(i + 1, &p) != 0) {
			err = -EIO;
		}
	}
	/* Сеть: текущая сохранённая запись (net set сохраняет сама) */
	{
		struct config_net n;

		(void)config_net_load(&n);
		if (config_net_save(&n) != 0) {
			err = -EIO;
		}
	}
	if (err != 0) {
		shell_error(sh, "save failed");
	} else {
		shell_print(sh, "config saved");
	}
	return err;
}

static int cmd_config_reset(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	config_factory_reset();
	shell_print(sh, "factory reset: rebooting");
	k_sleep(K_MSEC(200));
	sys_reboot(SYS_REBOOT_WARM);
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_config,
	SHELL_CMD(show, NULL, "Show settings (flash + factory)", cmd_config_show),
	SHELL_CMD(save, NULL, "Save current state to flash", cmd_config_save),
	SHELL_CMD(reset, NULL, "Factory reset: erase moxa/*, reboot",
		  cmd_config_reset),
	SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(config, &sub_config, "Settings (flash, moxa/*)", NULL);
