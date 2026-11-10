/*
 * net_mgr: сеть. Статический IPv4 или DHCP. Только «применение»:
 * хранение настроек (flash, заводские значения) — в модуле config.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/net_ip.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/net_mgmt.h>
#include <zephyr/net/net_event.h>

#if IS_ENABLED(CONFIG_NET_DHCPV4)
#include <zephyr/net/dhcpv4.h>
#endif

#include "net_mgr.h"

LOG_MODULE_REGISTER(net_mgr, LOG_LEVEL_INF);

#define NET_EVENTS (NET_EVENT_IPV4_ADDR_ADD | NET_EVENT_IPV4_ADDR_DEL)
#define IF_EVENTS  (NET_EVENT_IF_UP | NET_EVENT_IF_DOWN)

static struct net_mgmt_event_callback ip_cb;
static struct net_mgmt_event_callback if_cb;

static struct net_if *iface;
static struct net_mgr_cfg cur; /* применённая конфигурация */

static void ip_handler(struct net_mgmt_event_callback *cb, uint64_t event,
		       struct net_if *iface)
{
	ARG_UNUSED(cb);

	if (event == NET_EVENT_IPV4_ADDR_ADD) {
		struct net_in_addr *addr =
			net_if_ipv4_get_global_addr(iface, NET_ADDR_PREFERRED);
		char buf[NET_INET_ADDRSTRLEN];

		if (addr != NULL &&
		    net_addr_ntop(NET_AF_INET, addr, buf, sizeof(buf)) != NULL) {
			LOG_INF("IPv4 address: %s", buf);
		}
	} else if (event == NET_EVENT_IPV4_ADDR_DEL) {
		LOG_WRN("IPv4 address removed");
	}
}

static void if_handler(struct net_mgmt_event_callback *cb, uint64_t event,
		       struct net_if *iface)
{
	ARG_UNUSED(cb);
	ARG_UNUSED(iface);

	LOG_INF("Ethernet link %s", event == NET_EVENT_IF_UP ? "up" : "down");
}

/*
 * Формирует struct net_in_addr из 4 октетов a.b.c.d.
 * Конвенция стека: байты s4_addr в памяти идут по порядку
 * (как в DHCP-пакете), поэтому упакованное значение — через net_htonl().
 */
static void ip4_from_octets(const uint8_t octets[4], struct net_in_addr *addr)
{
	addr->s4_addr32[0] = net_htonl(((uint32_t)octets[0] << 24) |
				       ((uint32_t)octets[1] << 16) |
				       ((uint32_t)octets[2] << 8) |
				       (uint32_t)octets[3]);
}

static bool gw_is_set(const uint8_t gw[4])
{
	return gw[0] | gw[1] | gw[2] | gw[3];
}

/* Удаляет текущий IPv4-адрес интерфейса (DHCP-leased или старый static). */
static void remove_current_addr(void)
{
	struct net_in_addr *old =
		net_if_ipv4_get_global_addr(iface, NET_ADDR_PREFERRED);

	if (old != NULL) {
		(void)net_if_ipv4_addr_rm(iface, old);
	}
}

static int apply_static(const struct net_mgr_cfg *cfg)
{
	struct net_in_addr addr;
	uint32_t mask;

	if (cur.mode == NET_MGR_MODE_DHCP) {
#if IS_ENABLED(CONFIG_NET_DHCPV4)
		net_dhcpv4_stop(iface);
#endif
	}

	remove_current_addr();

	ip4_from_octets(cfg->ip, &addr);
	if (net_if_ipv4_addr_add(iface, &addr, NET_ADDR_MANUAL, 0) == NULL) {
		LOG_ERR("failed to add static IP %u.%u.%u.%u",
			cfg->ip[0], cfg->ip[1], cfg->ip[2], cfg->ip[3]);
		return -EIO;
	}

	/*
	 * net_if_ipv4_addr_add() выдаёт адресу netmask из
	 * CONFIG_NET_IPV4_DEFAULT_NETMASK (через net_htonl());
	 * при ином префиксе ставим свой в том же представлении.
	 */
	if (cfg->prefix != CONFIG_NET_IPV4_DEFAULT_NETMASK) {
		struct net_in_addr netmask;

		mask = UINT32_MAX << (32 - cfg->prefix);
		netmask.s4_addr32[0] = net_htonl(mask);
		if (!net_if_ipv4_set_netmask_by_addr(iface, &addr, &netmask)) {
			LOG_WRN("failed to set netmask /%u", cfg->prefix);
		}
	}

	if (gw_is_set(cfg->gw)) {
		struct net_in_addr gw;

		ip4_from_octets(cfg->gw, &gw);
		net_if_ipv4_set_gw(iface, &gw);
	} else {
		/* Чистим шлюз от предыдущей настройки. */
		struct net_in_addr zero;

		ip4_from_octets((const uint8_t[]){ 0, 0, 0, 0 }, &zero);
		net_if_ipv4_set_gw(iface, &zero);
	}

	return 0;
}

static int apply_dhcp(void)
{
#if IS_ENABLED(CONFIG_NET_DHCPV4)
	/* Статический адрес DHCP не удалит сам — снимаем его. */
	if (cur.mode == NET_MGR_MODE_STATIC) {
		remove_current_addr();
	}
	net_dhcpv4_start(iface);
	LOG_INF("DHCP started");
	return 0;
#else
	LOG_ERR("DHCP is not enabled (CONFIG_NET_DHCPV4)");
	return -ENOTSUP;
#endif
}

static void log_cfg(const struct net_mgr_cfg *cfg)
{
	if (cfg->mode == NET_MGR_MODE_STATIC) {
		LOG_INF("config: static %u.%u.%u.%u/%u gw %u.%u.%u.%u",
			cfg->ip[0], cfg->ip[1], cfg->ip[2], cfg->ip[3],
			cfg->prefix, cfg->gw[0], cfg->gw[1],
			cfg->gw[2], cfg->gw[3]);
	} else {
		LOG_INF("config: dhcp");
	}
}

int net_mgr_apply(const struct net_mgr_cfg *cfg)
{
	int err = (cfg->mode == NET_MGR_MODE_STATIC) ?
		  apply_static(cfg) : apply_dhcp();

	if (err == 0) {
		cur = *cfg;
		log_cfg(cfg);
	}
	return err;
}

int net_mgr_get_cfg(struct net_mgr_cfg *cfg)
{
	if (cfg == NULL) {
		return -EINVAL;
	}
	*cfg = cur;
	return 0;
}

int net_mgr_init(void)
{
	iface = net_if_get_default();
	if (iface == NULL) {
		LOG_ERR("no network interface");
		return -ENODEV;
	}

	net_mgmt_init_event_callback(&ip_cb, ip_handler, NET_EVENTS);
	net_mgmt_add_event_callback(&ip_cb);
	net_mgmt_init_event_callback(&if_cb, if_handler, IF_EVENTS);
	net_mgmt_add_event_callback(&if_cb);
	return 0;
}
