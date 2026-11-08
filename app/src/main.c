/*
 * stm32_moxa: сервер последовательных портов на Nucleo-F767ZI.
 * Этап 1: сеть (DHCP), 7 портов UART, shell с командами port.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "bridge.h"
#include "net_mgr.h"
#include "uart_port.h"

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

static const struct gpio_dt_spec led = GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios);

int main(void)
{
	const struct line_cfg def = {
		.baud = CONFIG_MOXA_DEFAULT_BAUD,
		.data_bits = 8,
		.parity = LC_PARITY_NONE,
		.stop_bits = LC_STOP_1,
		.flow = LC_FLOW_NONE,
	};

	LOG_INF("stm32_moxa starting, %d ports", uart_port_count());

	for (int i = 0; i < uart_port_count(); i++) {
		int err = uart_port_open(i, &def, NULL, NULL);

		LOG_INF("port %d: %s, %s, %s", i + 1, uart_port_name(i),
			uart_port_is_dma(i) ? "DMA" : "IRQ",
			err == 0 ? "open" : "FAILED");
	}

	(void)net_mgr_init();

	if (bridge_init() == 0) {
		LOG_INF("bridge: ports %u..%u", bridge_tcp_port(0),
			bridge_tcp_port(uart_port_count() - 1));
	}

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
