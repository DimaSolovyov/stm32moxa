/*
 * rfc2217: разбор Telnet и COM-PORT-OPTION (RFC 854, RFC 2217).
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include <string.h>

#include "rfc2217.h"

enum {
	ST_DATA = 0,
	ST_IAC,
	ST_OPT,
	ST_SB,
	ST_SB_IAC,
};

/* Опции, которые мы поддерживаем, как биты в us/him */
#define OPTBIT_BINARY   0x01U
#define OPTBIT_SGA      0x02U
#define OPTBIT_COM_PORT 0x04U

/* Модемные линии: их нет, CD | DSR | CTS считаем активными */
#define MODEMSTATE_LINES 0xB0U

/* RFC-биты NOTIFY-LINESTATE */
#define RFC_LS_OVERRUN 0x02U
#define RFC_LS_PARITY  0x04U
#define RFC_LS_FRAMING 0x08U
#define RFC_LS_BREAK   0x10U

static uint8_t opt_bit(uint8_t opt)
{
	switch (opt) {
	case TN_OPT_BINARY:
		return OPTBIT_BINARY;
	case TN_OPT_SGA:
		return OPTBIT_SGA;
	case TN_OPT_COM_PORT:
		return OPTBIT_COM_PORT;
	default:
		return 0U;
	}
}

static void send_cmd(struct rfc2217 *c, uint8_t verb, uint8_t opt)
{
	const uint8_t b[3] = {TN_IAC, verb, opt};

	c->ops->net_send(c->ud, b, sizeof(b));
}

/* IAC SB 44 <cmd+100> <data, 0xFF удвоены> IAC SE */
static void send_sb(struct rfc2217 *c, uint8_t cmd, const uint8_t *data, size_t len)
{
	uint8_t out[6 + 2 * RFC2217_SB_MAX];
	size_t o = 0;

	out[o++] = TN_IAC;
	out[o++] = TN_SB;
	out[o++] = TN_OPT_COM_PORT;
	out[o++] = cmd + CPO_SERVER_OFFSET;
	for (size_t i = 0; i < len && o < sizeof(out) - 3; i++) {
		out[o++] = data[i];
		if (data[i] == TN_IAC) {
			out[o++] = TN_IAC;
		}
	}
	out[o++] = TN_IAC;
	out[o++] = TN_SE;
	c->ops->net_send(c->ud, out, o);
}

static void send_sb_u8(struct rfc2217 *c, uint8_t cmd, uint8_t v)
{
	send_sb(c, cmd, &v, 1);
}

static bool bit_test(const uint8_t *map, uint8_t n)
{
	return (map[n / 8U] & (1U << (n % 8U))) != 0U;
}

static void bit_set(uint8_t *map, uint8_t n)
{
	map[n / 8U] |= (uint8_t)(1U << (n % 8U));
}

/* Переговоры: отвечаем только при смене состояния, без зацикливания */
static void handle_opt(struct rfc2217 *c, uint8_t verb, uint8_t opt)
{
	uint8_t bit = opt_bit(opt);

	switch (verb) {
	case TN_DO:
		if (bit == 0U) {
			if (!bit_test(c->refused_do, opt)) {
				bit_set(c->refused_do, opt);
				send_cmd(c, TN_WONT, opt);
			}
		} else if ((c->us & bit) == 0U) {
			c->us |= bit;
			send_cmd(c, TN_WILL, opt);
		}
		break;
	case TN_DONT:
		if (bit != 0U && (c->us & bit) != 0U) {
			c->us &= (uint8_t)~bit;
			send_cmd(c, TN_WONT, opt);
		}
		break;
	case TN_WILL:
		if (bit == 0U) {
			if (!bit_test(c->refused_will, opt)) {
				bit_set(c->refused_will, opt);
				send_cmd(c, TN_DONT, opt);
			}
		} else if ((c->him & bit) == 0U) {
			c->him |= bit;
			send_cmd(c, TN_DO, opt);
		}
		break;
	case TN_WONT:
		if (bit != 0U && (c->him & bit) != 0U) {
			c->him &= (uint8_t)~bit;
			send_cmd(c, TN_DONT, opt);
		}
		break;
	default:
		break;
	}
}

static void cur_cfg(struct rfc2217 *c, uint32_t *baud, uint8_t *ds, uint8_t *par, uint8_t *stop)
{
	uint32_t b = 0;
	uint8_t d = 8, p = RFC_PARITY_NONE, s = RFC_STOP_1;

	c->ops->get_cfg(c->ud, &b, &d, &p, &s);
	if (baud != NULL) {
		*baud = b;
	}
	if (ds != NULL) {
		*ds = d;
	}
	if (par != NULL) {
		*par = p;
	}
	if (stop != NULL) {
		*stop = s;
	}
}

static void cmd_set_control(struct rfc2217 *c, uint8_t v)
{
	uint8_t reply;

	switch (v) {
	case 4: /* запрос break */
		reply = c->brk ? 5U : 6U;
		break;
	case 5:
	case 6:
		if (c->ops->set_break(c->ud, v == 5U) == 0) {
			c->brk = (v == 5U);
		}
		reply = v;
		break;
	case 7: /* запрос DTR: линии нет, считаем включённой */
		reply = 8;
		break;
	case 8:
	case 9:
		reply = v;
		break;
	case 10: /* запрос RTS */
		reply = 11;
		break;
	case 11:
	case 12:
		reply = v;
		break;
	default:
		/* 0..3 и 13..19: управление потоком только "none" (XON/XOFF пока нет) */
		reply = 1;
		break;
	}
	send_sb_u8(c, CPO_SET_CONTROL, reply);
}

static void handle_com_port(struct rfc2217 *c, uint8_t cmd, const uint8_t *d, size_t len)
{
	uint32_t baud;
	uint8_t ds, par, stop;

	switch (cmd) {
	case CPO_SIGNATURE: {
		char sig[32];
		int n = snprintf(sig, sizeof(sig), "stm32_moxa port %d", c->idx + 1);

		send_sb(c, cmd, (const uint8_t *)sig, (n > 0) ? (size_t)n : 0U);
		break;
	}
	case CPO_SET_BAUDRATE: {
		if (len < 4U) {
			return;
		}
		uint32_t req = ((uint32_t)d[0] << 24) | ((uint32_t)d[1] << 16) |
			       ((uint32_t)d[2] << 8) | d[3];

		if (req != 0U) {
			(void)c->ops->set_baud(c->ud, req);
		}
		cur_cfg(c, &baud, NULL, NULL, NULL);
		const uint8_t be[4] = {(uint8_t)(baud >> 24), (uint8_t)(baud >> 16),
				       (uint8_t)(baud >> 8), (uint8_t)baud};

		send_sb(c, cmd, be, sizeof(be));
		break;
	}
	case CPO_SET_DATASIZE:
		if (len < 1U) {
			return;
		}
		cur_cfg(c, NULL, &ds, &par, &stop);
		if (d[0] == 7U || d[0] == 8U) {
			(void)c->ops->set_format(c->ud, d[0], par, stop);
		}
		cur_cfg(c, NULL, &ds, NULL, NULL);
		send_sb_u8(c, cmd, ds);
		break;
	case CPO_SET_PARITY:
		if (len < 1U) {
			return;
		}
		cur_cfg(c, NULL, &ds, &par, &stop);
		if (d[0] >= RFC_PARITY_NONE && d[0] <= RFC_PARITY_EVEN) {
			(void)c->ops->set_format(c->ud, ds, d[0], stop);
		}
		cur_cfg(c, NULL, NULL, &par, NULL);
		send_sb_u8(c, cmd, par);
		break;
	case CPO_SET_STOPSIZE:
		if (len < 1U) {
			return;
		}
		cur_cfg(c, NULL, &ds, &par, &stop);
		if (d[0] >= RFC_STOP_1 && d[0] <= RFC_STOP_1_5) {
			(void)c->ops->set_format(c->ud, ds, par, d[0]);
		}
		cur_cfg(c, NULL, NULL, NULL, &stop);
		send_sb_u8(c, cmd, stop);
		break;
	case CPO_SET_CONTROL:
		if (len < 1U) {
			return;
		}
		cmd_set_control(c, d[0]);
		break;
	case CPO_FLOWCONTROL_SUSPEND:
	case CPO_FLOWCONTROL_RESUME:
		c->ops->suspend(c->ud, cmd == CPO_FLOWCONTROL_SUSPEND);
		send_sb(c, cmd, NULL, 0);
		break;
	case CPO_SET_LINESTATE_MASK:
		if (len < 1U) {
			return;
		}
		c->linestate_mask = d[0];
		send_sb_u8(c, cmd, d[0]);
		break;
	case CPO_SET_MODEMSTATE_MASK:
		if (len < 1U) {
			return;
		}
		c->modemstate_mask = d[0];
		send_sb_u8(c, cmd, d[0]);
		send_sb_u8(c, CPO_NOTIFY_MODEMSTATE, MODEMSTATE_LINES & c->modemstate_mask);
		break;
	case CPO_PURGE_DATA:
		if (len < 1U || d[0] < 1U || d[0] > 3U) {
			return;
		}
		c->ops->purge(c->ud, (d[0] & 1U) != 0U, (d[0] & 2U) != 0U);
		send_sb_u8(c, cmd, d[0]);
		break;
	default:
		break;
	}
}

static void handle_sb(struct rfc2217 *c)
{
	if (c->sb_overflow || c->sb_len < 2U || c->sb[0] != TN_OPT_COM_PORT) {
		return;
	}
	handle_com_port(c, c->sb[1], &c->sb[2], c->sb_len - 2U);
}

static void sb_put(struct rfc2217 *c, uint8_t b)
{
	if (c->sb_len < sizeof(c->sb)) {
		c->sb[c->sb_len++] = b;
	} else {
		c->sb_overflow = true;
	}
}

void rfc2217_init(struct rfc2217 *c, const struct rfc2217_ops *ops, void *ud, int idx)
{
	memset(c, 0, sizeof(*c));
	c->ops = ops;
	c->ud = ud;
	c->idx = idx;
	c->state = ST_DATA;
}

void rfc2217_start(struct rfc2217 *c)
{
	c->us |= OPTBIT_BINARY | OPTBIT_SGA | OPTBIT_COM_PORT;
	c->him |= OPTBIT_BINARY | OPTBIT_SGA;
	send_cmd(c, TN_WILL, TN_OPT_BINARY);
	send_cmd(c, TN_DO, TN_OPT_BINARY);
	send_cmd(c, TN_WILL, TN_OPT_SGA);
	send_cmd(c, TN_DO, TN_OPT_SGA);
	send_cmd(c, TN_WILL, TN_OPT_COM_PORT);
}

size_t rfc2217_input(struct rfc2217 *c, const uint8_t *in, size_t n)
{
	size_t i = 0;

	while (i < n) {
		uint8_t b = in[i];

		switch (c->state) {
		case ST_DATA: {
			if (b == TN_IAC) {
				c->state = ST_IAC;
				i++;
				break;
			}
			size_t j = i;

			while (j < n && in[j] != TN_IAC) {
				j++;
			}
			size_t run = j - i;
			size_t w = c->ops->uart_write(c->ud, &in[i], run);

			i += w;
			if (w < run) {
				return i; /* UART заполнен: остаток позже */
			}
			break;
		}
		case ST_IAC:
			if (b == TN_IAC) {
				/* IAC IAC -> байт 0xFF в данных */
				if (c->ops->uart_write(c->ud, &b, 1) == 0U) {
					return i;
				}
				c->state = ST_DATA;
			} else if (b == TN_DO || b == TN_DONT || b == TN_WILL || b == TN_WONT) {
				c->verb = b;
				c->state = ST_OPT;
			} else if (b == TN_SB) {
				c->sb_len = 0;
				c->sb_overflow = false;
				c->state = ST_SB;
			} else {
				/* NOP, GA и прочие команды без аргументов */
				c->state = ST_DATA;
			}
			i++;
			break;
		case ST_OPT:
			handle_opt(c, c->verb, b);
			c->state = ST_DATA;
			i++;
			break;
		case ST_SB:
			if (b == TN_IAC) {
				c->state = ST_SB_IAC;
			} else {
				sb_put(c, b);
			}
			i++;
			break;
		case ST_SB_IAC:
			if (b == TN_SE) {
				handle_sb(c);
				c->state = ST_DATA;
			} else {
				/* IAC IAC внутри SB -> 0xFF; прочее считаем данными SB */
				sb_put(c, b);
				c->state = ST_SB;
			}
			i++;
			break;
		default:
			c->state = ST_DATA;
			break;
		}
	}
	return i;
}

size_t rfc2217_escape(const uint8_t *in, size_t n, uint8_t *out, size_t out_cap,
		      size_t *consumed)
{
	size_t i = 0;
	size_t o = 0;

	for (; i < n; i++) {
		size_t need = (in[i] == TN_IAC) ? 2U : 1U;

		if (o + need > out_cap) {
			break;
		}
		out[o++] = in[i];
		if (need == 2U) {
			out[o++] = TN_IAC;
		}
	}
	if (consumed != NULL) {
		*consumed = i;
	}
	return o;
}

void rfc2217_notify_linestate(struct rfc2217 *c, uint8_t ls_bits)
{
	uint8_t v = 0;

	if ((ls_bits & RFC2217_LS_OVERRUN) != 0U) {
		v |= RFC_LS_OVERRUN;
	}
	if ((ls_bits & RFC2217_LS_PARITY) != 0U) {
		v |= RFC_LS_PARITY;
	}
	if ((ls_bits & RFC2217_LS_FRAMING) != 0U) {
		v |= RFC_LS_FRAMING;
	}
	if ((ls_bits & RFC2217_LS_BREAK) != 0U) {
		v |= RFC_LS_BREAK;
	}
	v &= c->linestate_mask;
	if (v != 0U) {
		send_sb_u8(c, CPO_NOTIFY_LINESTATE, v);
	}
}
