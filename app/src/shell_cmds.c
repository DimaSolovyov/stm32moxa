/*
 * shell_cmds: команды shell. Этап 1: port list/show/stats/set/test.
 * Изменения портов применяются и сохраняются во flash через config
 * (W0.3/W0.4).
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>

#include "bridge.h"
#include "config.h"
#include "uart_port.h"

static int parse_port(const struct shell *sh, const char *arg)
{
	char *end;
	long n = strtol(arg, &end, 10);

	if (*end != '\0' || n < 1 || n > uart_port_count()) {
		shell_error(sh, "port must be 1..%d", uart_port_count());
		return -1;
	}
	return (int)n - 1;
}

static void print_port_line(const struct shell *sh, int i)
{
	struct config_port saved;
	struct line_cfg cfg;
	struct port_stats st;
	char fmt[8];
	char tcp[12];
	char client[32];
	char note[32] = "";

	uart_port_get_cfg(i, &cfg);
	uart_port_stats(i, &st, false);
	line_cfg_format(&cfg, fmt, sizeof(fmt));
	snprintf(tcp, sizeof(tcp), "%u/%u", bridge_tcp_port(i), bridge_rfc2217_port(i));
	bridge_client_str(i, client, sizeof(client));

	/* live ≠ сохранённое (записи нет — заводское): RFC2217-клиент
	 * поменял параметры
	 */
	{
		int err = config_port_load(i + 1, &saved);

		if ((err == 0 || err == -ENOENT) &&
		    line_cfg_diff(&cfg, &saved.cfg)) {
			char sfmt[8];

			line_cfg_format(&saved.cfg, sfmt, sizeof(sfmt));
			snprintf(note, sizeof(note), " [saved: %u %s]",
				 saved.cfg.baud, sfmt);
		}
	}

	shell_print(sh, "%-4d %-7s %-4s %-5s %8u %-5s %-9s %-25s %10u %10u %8u%s",
		    i + 1, uart_port_name(i), uart_port_is_dma(i) ? "DMA" : "IRQ",
		    uart_port_is_open(i) ? "open" : "off",
		    cfg.baud, fmt, tcp, client,
		    st.rx_bytes, st.tx_bytes, st.rx_dropped, note);
}

static int cmd_port_list(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	shell_print(sh, "%-4s %-7s %-4s %-5s %8s %-5s %-9s %-25s %10s %10s %8s",
		    "Port", "UART", "Mode", "State", "Baud", "Fmt", "TCP", "Client",
		    "RX", "TX", "Dropped");
	for (int i = 0; i < uart_port_count(); i++) {
		print_port_line(sh, i);
	}
	return 0;
}

static int cmd_port_stats(const struct shell *sh, size_t argc, char **argv)
{
	int i = parse_port(sh, argv[1]);
	bool reset = argc > 2 && strcmp(argv[2], "reset") == 0;
	struct port_stats st;

	if (i < 0) {
		return -EINVAL;
	}

	uart_port_stats(i, &st, reset);
	shell_print(sh, "port %d (%s):", i + 1, uart_port_name(i));
	shell_print(sh, "  rx_bytes    %u", st.rx_bytes);
	shell_print(sh, "  tx_bytes    %u", st.tx_bytes);
	shell_print(sh, "  rx_dropped  %u", st.rx_dropped);
	shell_print(sh, "  overrun     %u", st.overrun);
	shell_print(sh, "  parity_err  %u", st.parity_err);
	shell_print(sh, "  framing_err %u", st.framing_err);
	shell_print(sh, "  breaks      %u", st.breaks);
	if (reset) {
		shell_print(sh, "  (counters reset)");
	}
	return 0;
}

static int cmd_port_set(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	int i = parse_port(sh, argv[1]);
	struct line_cfg cfg;
	int err;

	if (i < 0) {
		return -EINVAL;
	}
	uart_port_get_cfg(i, &cfg);

	if (strcmp(argv[2], "baud") == 0) {
		char *end;
		unsigned long baud = strtoul(argv[3], &end, 10);

		if (*end != '\0' || baud == 0) {
			shell_error(sh, "bad baud rate: %s", argv[3]);
			return -EINVAL;
		}
		cfg.baud = baud;
	} else if (strcmp(argv[2], "format") == 0) {
		if (line_cfg_parse_format(argv[3], &cfg) != 0) {
			shell_error(sh, "bad format: %s (use e.g. 8N1, 7E1, 8N2)", argv[3]);
			return -EINVAL;
		}
	} else if (strcmp(argv[2], "flow") == 0) {
		if (strcmp(argv[3], "none") == 0) {
			cfg.flow = LC_FLOW_NONE;
		} else if (strcmp(argv[3], "xonxoff") == 0) {
			cfg.flow = LC_FLOW_XONXOFF;
		} else {
			shell_error(sh, "flow: none|xonxoff");
			return -EINVAL;
		}
	} else {
		shell_error(sh, "unknown parameter: %s (baud|format|flow)", argv[2]);
		return -EINVAL;
	}

	struct config_port cp;

	cp.cfg = cfg;
	err = config_apply_port(i + 1, &cp);
	if (err != 0) {
		shell_error(sh, "apply failed: %d", err);
		return err;
	}
	print_port_line(sh, i);
	return 0;
}

/* Петля TX-RX: на порту должна стоять перемычка между TX и RX */
static int port_test_run(const struct shell *sh, int i)
{
	static uint8_t tx[256];
	static uint8_t rx[256];
	struct line_cfg cfg;
	size_t got = 0;

	if (!uart_port_is_open(i)) {
		shell_error(sh, "port %d: not open", i + 1);
		return -EIO;
	}

	for (size_t k = 0; k < sizeof(tx); k++) {
		tx[k] = (uint8_t)(k ^ (0x5A + i));
	}

	uart_port_get_cfg(i, &cfg);
	/* Время передачи 256 байт * 11 бит + запас 200 мс */
	int64_t deadline = k_uptime_get() +
			   (int64_t)sizeof(tx) * 11 * 1000 / cfg.baud + 200;

	uart_port_purge(i, true, false);

	size_t sent = uart_port_write(i, tx, sizeof(tx));

	while (got < sent && k_uptime_get() < deadline) {
		got += uart_port_read(i, rx + got, sizeof(rx) - got);
		k_msleep(2);
	}

	if (sent < sizeof(tx)) {
		shell_error(sh, "port %d (%s): FAIL, TX buffer full (%u/%u)",
			    i + 1, uart_port_name(i), (unsigned)sent, (unsigned)sizeof(tx));
		return -EIO;
	}
	if (got != sent) {
		shell_error(sh, "port %d (%s): FAIL, received %u of %u bytes",
			    i + 1, uart_port_name(i), (unsigned)got, (unsigned)sent);
		return -EIO;
	}
	for (size_t k = 0; k < got; k++) {
		if (rx[k] != tx[k]) {
			shell_error(sh, "port %d (%s): FAIL, mismatch at byte %u",
				    i + 1, uart_port_name(i), (unsigned)k);
			return -EIO;
		}
	}

	shell_print(sh, "port %d (%s): OK, %u bytes", i + 1, uart_port_name(i),
		    (unsigned)got);
	return 0;
}

/* На время теста мост не трогает RX/TX порта, иначе он заберёт эхо */
static int port_test_one(const struct shell *sh, int i)
{
	bridge_pause(i, true);
	int err = port_test_run(sh, i);

	bridge_pause(i, false);
	return err;
}

static int cmd_port_test(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);

	if (strcmp(argv[1], "all") == 0) {
		int fails = 0;

		for (int i = 0; i < uart_port_count(); i++) {
			if (port_test_one(sh, i) != 0) {
				fails++;
			}
		}
		shell_print(sh, "%d of %d ports OK", uart_port_count() - fails,
			    uart_port_count());
		return fails ? -EIO : 0;
	}

	int i = parse_port(sh, argv[1]);

	return i < 0 ? -EINVAL : port_test_one(sh, i);
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_port,
	SHELL_CMD_ARG(list, NULL, "List ports", cmd_port_list, 1, 0),
	SHELL_CMD_ARG(stats, NULL, "<n> [reset]  Port counters", cmd_port_stats, 2, 1),
	SHELL_CMD_ARG(set, NULL,
		      "<n> baud <rate> | format <8N1> | flow <none|xonxoff>",
		      cmd_port_set, 4, 0),
	SHELL_CMD_ARG(test, NULL,
		      "<n|all>  Loopback test, needs TX-RX jumper", cmd_port_test, 2, 0),
	SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(port, &sub_port, "Serial ports", NULL);
