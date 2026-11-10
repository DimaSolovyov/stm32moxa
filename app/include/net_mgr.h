/*
 * net_mgr: Ethernet. Статический IPv4 или DHCP.
 *
 * Хранение и заводские значения настроек — в модуле config (W0.3/W0.4):
 * config.c читает/сохраняет запись moxa/net и вызывает net_mgr_apply().
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef MOXA_NET_MGR_H_
#define MOXA_NET_MGR_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum net_mgr_mode {
	NET_MGR_MODE_DHCP = 0,
	NET_MGR_MODE_STATIC = 1,
};

struct net_mgr_cfg {
	enum net_mgr_mode mode;
	uint8_t ip[4];
	uint8_t prefix;
	uint8_t gw[4];
};

/*
 * Поднимает Ethernet-интерфейс и события net. Перед вызовом:
 * config_init(). Конфигурация здесь не применяется — отдельно, через
 * net_mgr_apply() (в main из config).
 */
int net_mgr_init(void);

/* Текущая (применённая) конфигурация. */
int net_mgr_get_cfg(struct net_mgr_cfg *cfg);

/* Применяет конфигурацию к интерфейсу (без сохранения во flash). */
int net_mgr_apply(const struct net_mgr_cfg *cfg);

#ifdef __cplusplus
}
#endif

#endif /* MOXA_NET_MGR_H_ */
