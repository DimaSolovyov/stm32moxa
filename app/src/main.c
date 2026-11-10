/*
 * stm32_moxa: сервер последовательных портов на Nucleo-F767ZI.
 * Сеть: статический IP или DHCP (настройка — shell `net set`, flash),
 * 7 портов UART, shell с командами port.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#ifdef CONFIG_HTTP_SERVER
#include <zephyr/net/http/service.h>
#endif

#include "bridge.h"
#include "config.h"
#include "net_mgr.h"
#include "uart_port.h"

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

static const struct gpio_dt_spec led = GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios);

int main(void)
{
	LOG_INF("stm32_moxa starting, %d ports", uart_port_count());

	/* Настройки (FCB): все записи moxa/; до net_mgr и bridge */
	if (config_init() != 0) {
		LOG_WRN("settings unavailable: factory config, not persistent");
	}

	for (int i = 0; i < uart_port_count(); i++) {
		struct config_port cp;
		int err_uart;

		/* 0 — из flash, -ENOENT — заводские значения */
		(void)config_port_load(i + 1, &cp);
		err_uart = uart_port_open(i, &cp.cfg, NULL, NULL);

		LOG_INF("port %d: %s, %s, %s", i + 1, uart_port_name(i),
			uart_port_is_dma(i) ? "DMA" : "IRQ",
			err_uart == 0 ? "open" : "FAILED");
	}

	(void)net_mgr_init();
	{
		struct config_net cn;

		(void)config_net_load(&cn);
		if (config_net_apply(&cn, 0) != 0) {
			LOG_ERR("failed to apply net config");
		}
	}

	if (bridge_init() == 0) {
		LOG_INF("bridge: ports %u..%u", bridge_tcp_port(0),
			bridge_tcp_port(uart_port_count() - 1));
	}

#ifdef CONFIG_HTTP_SERVER
	http_server_start();
	LOG_INF("web: http server on port 80");
#endif

	/* Пульс на LD1: значит, прошивка жива */
	if (gpio_is_ready_dt(&led)) {
		gpio_pin_configure_dt(&led, GPIO_OUTPUT_INACTIVE);
	}
	for (;;) {
		if (gpio_is_ready_dt(&led)) {
			gpio_pin_toggle_dt(&led);
		}
		k_msleep(500);
	}

	return 0;
}
