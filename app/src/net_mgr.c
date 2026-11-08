/*
 * net_mgr: сеть. На этапе 1 только DHCP и вывод адреса в лог.
 * Статический IP и имя для mDNS появятся вместе с config (этап 3).
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/dhcpv4.h>
#include <zephyr/net/net_mgmt.h>
#include <zephyr/net/net_event.h>

#include "net_mgr.h"

LOG_MODULE_REGISTER(net_mgr, LOG_LEVEL_INF);

#define NET_EVENTS (NET_EVENT_IPV4_ADDR_ADD | NET_EVENT_IPV4_ADDR_DEL)
#define IF_EVENTS  (NET_EVENT_IF_UP | NET_EVENT_IF_DOWN)

static struct net_mgmt_event_callback ip_cb;
static struct net_mgmt_event_callback if_cb;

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

int net_mgr_init(void)
{
	struct net_if *iface = net_if_get_default();

	if (iface == NULL) {
		LOG_ERR("no network interface");
		return -ENODEV;
	}

	net_mgmt_init_event_callback(&ip_cb, ip_handler, NET_EVENTS);
	net_mgmt_add_event_callback(&ip_cb);
	net_mgmt_init_event_callback(&if_cb, if_handler, IF_EVENTS);
	net_mgmt_add_event_callback(&if_cb);

	net_dhcpv4_start(iface);
	LOG_INF("DHCP started");
	return 0;
}
