/*
 * net_cmds: shell-команды управления сетью.
 *   net show                  — текущая конфигурация и адрес;
 *   net set static <ip>/[plen] [gw] — статический IP (сохраняется во flash);
 *   net set dhcp              — DHCP (сохраняется во flash);
 *   net reset                 — заводские настройки из devicetree.
 *
 * Хранение и применение — через config (W0.3/W0.4): применение идёт
 * через k_work с задержкой ~0.5 с, чтобы ответ ушёл до смены линка.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/net_ip.h>
#include <zephyr/shell/shell.h>

#include "config.h"
#include "net_mgr.h"

/* Задержка перед применением: shell/веб-ответ уходит до смены линка. */
#define NET_APPLY_DELAY_MS 500

static int parse_ip(const struct shell *sh, const char *arg, uint8_t out[4])
{
	struct in_addr addr;

	if (net_addr_pton(AF_INET, arg, &addr) != 0) {
		shell_error(sh, "bad IP address: %s", arg);
		return -EINVAL;
	}
	memcpy(out, addr.s4_addr, 4);
	return 0;
}

/* Разбирает "<a.b.c.d>[/prefix]", prefix по умолчанию 24. */
static int parse_ip_prefix(const struct shell *sh, const char *arg,
			   uint8_t ip[4], uint8_t *prefix)
{
	char buf[16];
	const char *slash = strchr(arg, '/');
	size_t n = slash ? (size_t)(slash - arg) : strlen(arg);
	int err;

	if (n >= sizeof(buf)) {
		shell_error(sh, "bad IP address: %s", arg);
		return -EINVAL;
	}
	memcpy(buf, arg, n);
	buf[n] = '\0';

	err = parse_ip(sh, buf, ip);
	if (err != 0) {
		return err;
	}
	if (slash != NULL) {
		char *end;
		long plen = strtol(slash + 1, &end, 10);

		if (end == slash + 1 || *end != '\0' || plen < 1 || plen > 32) {
			shell_error(sh, "bad prefix: %s (1..32)", slash + 1);
			return -EINVAL;
		}
		*prefix = (uint8_t)plen;
	}
	return 0;
}

static void print_active_addr(const struct shell *sh)
{
	struct net_if *ifp = net_if_get_default();
	struct net_in_addr *addr;
	char buf[NET_INET_ADDRSTRLEN];

	if (ifp != NULL &&
	    (addr = net_if_ipv4_get_global_addr(ifp, NET_ADDR_PREFERRED)) !=
	    NULL &&
	    net_addr_ntop(NET_AF_INET, addr, buf, sizeof(buf)) != NULL) {
		shell_print(sh, "  address   %s", buf);
		return;
	}
	shell_print(sh, "  address   (none)");
}

static int cmd_net_show(const struct shell *sh, size_t argc, char **argv)
{
	struct net_mgr_cfg cfg;
	struct config_net saved;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	if (net_mgr_get_cfg(&cfg) != 0) {
		shell_error(sh, "no config");
		return -EIO;
	}
	if (cfg.mode == NET_MGR_MODE_STATIC) {
		shell_print(sh, "mode      static");
		shell_print(sh, "  ip        %u.%u.%u.%u/%u",
			    cfg.ip[0], cfg.ip[1], cfg.ip[2], cfg.ip[3],
			    cfg.prefix);
		if (cfg.gw[0] | cfg.gw[1] | cfg.gw[2] | cfg.gw[3]) {
			shell_print(sh, "  gateway   %u.%u.%u.%u",
				    cfg.gw[0], cfg.gw[1], cfg.gw[2], cfg.gw[3]);
		}
	} else {
		shell_print(sh, "mode      dhcp");
	}
	(void)config_net_load(&saved);
	if (saved.dns[0] != '\0') {
		shell_print(sh, "  dns       %s", saved.dns);
	}
	if (saved.hostname[0] != '\0') {
		shell_print(sh, "  hostname  %s", saved.hostname);
	}
	print_active_addr(sh);
	return 0;
}

static int cmd_net_set_static(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t ip[4];
	uint8_t prefix = 24;
	uint8_t gw[4] = { 0 };
	struct config_net cn;
	int err;

	err = parse_ip_prefix(sh, argv[1], ip, &prefix);
	if (err == 0 && argc > 2) {
		err = parse_ip(sh, argv[2], gw);
	}
	if (err != 0) {
		return err;
	}

	/* dns/hostname сохраняем из текущей записи */
	(void)config_net_load(&cn);
	cn.mode = NET_MGR_MODE_STATIC;
	memcpy(cn.ip, ip, 4);
	cn.prefix = prefix;
	memcpy(cn.gw, gw, 4);

	err = config_apply_net(&cn, NET_APPLY_DELAY_MS);
	if (err != 0) {
		shell_error(sh, "set static failed: %d", err);
		return err;
	}
	shell_print(sh, "static %u.%u.%u.%u/%u saved, applying in ~0.5 s",
		    ip[0], ip[1], ip[2], ip[3], prefix);
	return 0;
}

static int cmd_net_set_dhcp(const struct shell *sh, size_t argc, char **argv)
{
	struct config_net cn;
	int err;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	(void)config_net_load(&cn);
	cn.mode = NET_MGR_MODE_DHCP;
	err = config_apply_net(&cn, NET_APPLY_DELAY_MS);
	if (err != 0) {
		shell_error(sh, "set dhcp failed: %d", err);
		return err;
	}
	shell_print(sh, "dhcp saved, applying in ~0.5 s");
	return 0;
}

static int cmd_net_reset(const struct shell *sh, size_t argc, char **argv)
{
	struct config_net cn;
	int err;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	err = config_net_reset();
	if (err != 0 && err != -ENOENT) {
		shell_error(sh, "reset failed: %d", err);
		return err;
	}
	/* Заводские значения (devicetree) */
	(void)config_net_load(&cn);
	err = config_net_apply(&cn, NET_APPLY_DELAY_MS);
	if (err != 0) {
		shell_error(sh, "factory config apply failed: %d", err);
		return err;
	}
	shell_print(sh, "factory config applying in ~0.5 s, flash override removed");
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_net_set,
	SHELL_CMD_ARG(static, NULL,
		      "<ip>/[prefix] [gw]  Static IP, saved to flash",
		      cmd_net_set_static, 2, 1),
	SHELL_CMD_ARG(dhcp, NULL, "Enable DHCP, saved to flash",
		      cmd_net_set_dhcp, 1, 0),
	SHELL_SUBCMD_SET_END
);

SHELL_STATIC_SUBCMD_SET_CREATE(sub_net,
	SHELL_CMD(show, NULL, "Show current network config", cmd_net_show),
	SHELL_CMD(set, &sub_net_set, "Change network mode", NULL),
	SHELL_CMD(reset, NULL, "Factory config (devicetree)", cmd_net_reset),
	SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(net, &sub_net, "Network", NULL);
