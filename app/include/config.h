/*
 * config: единственная точка для всех настроек (подсистема settings,
 * FCB-бэкенд). Этапы W0.3 (настройки) + W0.4 (слой «применить»).
 *
 * Ключи во flash (группа "moxa/"):
 *   moxa/port/<n> — параметры порта (struct line_cfg), n = 1..N
 *                   (нумерация как в shell и вебе);
 *   moxa/net      — сеть (struct config_net);
 *   moxa/auth     — пароль, ведётся в login.c; config_factory_reset()
 *                   её стирает.
 *
 * Заводские значения: сеть — devicetree-узел moxa,net-config;
 * порт — CONFIG_MOXA_DEFAULT_BAUD, 8N1, без flow control.
 *
 * Функции применения (config_apply_port / config_apply_net) общие для
 * shell и веба — логика не дублируется.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef MOXA_CONFIG_H_
#define MOXA_CONFIG_H_

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/net/hostname.h>

#include "net_mgr.h"
#include "uart_port.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CONFIG_MOXA_DNS_MAX_LEN 16 /* "a.b.c.d" + NUL */

struct config_port {
	struct line_cfg cfg;
};

struct config_net {
	uint8_t mode; /* enum net_mgr_mode */
	uint8_t ip[4];
	uint8_t prefix;
	uint8_t gw[4];
	char dns[CONFIG_MOXA_DNS_MAX_LEN];
	char hostname[NET_HOSTNAME_MAX_LEN + 1];
};

/*
 * Инициализирует подсистему settings (FCB). Вызывается перед всеми
 * config_* и перед net_mgr_init(). При сбое настройки не сохраняются,
 * действуют заводские значения.
 */
int config_init(void);

/* Корректность line_cfg (baud, data_bits, parity, stop, flow). */
bool config_port_cfg_valid(const struct line_cfg *c);

/*
 * Читает настройку порта (n = 1..N). 0 — запись есть во flash;
 * -ENOENT — записи нет, в out заводские значения. -EINVAL — n вне
 * диапазона.
 */
int config_port_load(int n, struct config_port *out);
int config_port_save(int n, const struct config_port *p);
int config_port_reset(int n);

/* Сеть, семантика как у config_port_load. */
int config_net_load(struct config_net *out);
int config_net_save(const struct config_net *n);
int config_net_reset(void);

/*
 * Применяет параметры порта: пауза моста, отключение TCP-клиента
 * (bridge_client_kick; поток порта закроет его и, если это был RFC2217,
 * восстановит сохранённую настройку — ждём ухода клиента, до ~200 мс),
 * переконфигурация UART (close -> open, кольца очищаются), снятие паузы,
 * сохранение во flash. Общая для shell и веба.
 */
int config_apply_port(int n, const struct config_port *p);

/*
 * Сохраняет сетевую настройку и применяет её через k_work после
 * delay_ms. Задержка нужна, чтобы (например) веб-ответ ушёл до того, как
 * сменится линк. 0 — применить как можно скорее.
 */
int config_apply_net(const struct config_net *n, int32_t delay_ms);

/* Как config_apply_net, но без сохранения во flash (net reset, старт). */
int config_net_apply(const struct config_net *n, int32_t delay_ms);

/* Фабричный сброс: стирает все записи moxa/ (включая пароль). */
int config_factory_reset(void);

/* struct config_net -> struct net_mgr_cfg (dns/hostname не применяются). */
static inline void config_net_to_mgr(const struct config_net *n,
				     struct net_mgr_cfg *m)
{
	m->mode = (enum net_mgr_mode)n->mode;
	memcpy(m->ip, n->ip, 4);
	m->prefix = n->prefix;
	memcpy(m->gw, n->gw, 4);
}

#ifdef __cplusplus
}
#endif

#endif /* MOXA_CONFIG_H_ */
