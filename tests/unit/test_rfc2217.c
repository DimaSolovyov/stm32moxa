/*
 * Unit-тесты rfc2217.c на ПК: gcc -std=c11 -I app/include app/src/rfc2217.c этот_файл
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "rfc2217.h"

#define IAC TN_IAC
#define SB  TN_SB
#define SE  TN_SE
#define CP  TN_OPT_COM_PORT

static struct {
	uint8_t net[1024];
	size_t net_len;
	uint8_t uart[1024];
	size_t uart_len;
	size_t uart_limit; /* сколько ещё примет uart_write */

	uint32_t baud;
	uint8_t ds, par, stop;
	int set_baud_calls;
	uint32_t last_baud;
	int set_format_calls;
	int purge_calls;
	bool purge_rx, purge_tx;
	int break_calls;
	bool break_on;
	int suspend_calls;
	bool suspended;
} m;

static void m_net_send(void *ud, const uint8_t *b, size_t n)
{
	(void)ud;
	assert(m.net_len + n <= sizeof(m.net));
	memcpy(&m.net[m.net_len], b, n);
	m.net_len += n;
}

static size_t m_uart_write(void *ud, const uint8_t *b, size_t n)
{
	(void)ud;
	size_t k = n < m.uart_limit ? n : m.uart_limit;

	memcpy(&m.uart[m.uart_len], b, k);
	m.uart_len += k;
	m.uart_limit -= k;
	return k;
}

static int m_set_baud(void *ud, uint32_t baud)
{
	(void)ud;
	m.set_baud_calls++;
	m.last_baud = baud;
	m.baud = baud;
	return 0;
}

static int m_set_format(void *ud, uint8_t ds, uint8_t par, uint8_t stop)
{
	(void)ud;
	m.set_format_calls++;
	m.ds = ds;
	m.par = par;
	m.stop = stop;
	return 0;
}

static void m_get_cfg(void *ud, uint32_t *baud, uint8_t *ds, uint8_t *par, uint8_t *stop)
{
	(void)ud;
	*baud = m.baud;
	*ds = m.ds;
	*par = m.par;
	*stop = m.stop;
}

static void m_purge(void *ud, bool rx, bool tx)
{
	(void)ud;
	m.purge_calls++;
	m.purge_rx = rx;
	m.purge_tx = tx;
}

static int m_set_break(void *ud, bool on)
{
	(void)ud;
	m.break_calls++;
	m.break_on = on;
	return 0;
}

static void m_suspend(void *ud, bool on)
{
	(void)ud;
	m.suspend_calls++;
	m.suspended = on;
}

static const struct rfc2217_ops ops = {
	.net_send = m_net_send,
	.uart_write = m_uart_write,
	.set_baud = m_set_baud,
	.set_format = m_set_format,
	.get_cfg = m_get_cfg,
	.purge = m_purge,
	.set_break = m_set_break,
	.suspend = m_suspend,
};

static struct rfc2217 c;

static void reset(void)
{
	memset(&m, 0, sizeof(m));
	m.uart_limit = sizeof(m.uart);
	m.baud = 115200;
	m.ds = 8;
	m.par = RFC_PARITY_NONE;
	m.stop = RFC_STOP_1;
	rfc2217_init(&c, &ops, NULL, 1);
}

static void clear_net(void)
{
	m.net_len = 0;
}

static void feed(const uint8_t *b, size_t n)
{
	assert(rfc2217_input(&c, b, n) == n);
}

#define FEED(...)                                                                                  \
	do {                                                                                       \
		const uint8_t in_[] = {__VA_ARGS__};                                               \
		feed(in_, sizeof(in_));                                                            \
	} while (0)

#define EXPECT_NET(...)                                                                            \
	do {                                                                                       \
		const uint8_t exp_[] = {__VA_ARGS__};                                              \
		if (m.net_len != sizeof(exp_) || memcmp(m.net, exp_, sizeof(exp_)) != 0) {        \
			fprintf(stderr, "%s:%d: net mismatch, got %zu bytes:", __FILE__, __LINE__,  \
				m.net_len);                                                        \
			for (size_t k_ = 0; k_ < m.net_len; k_++) {                                \
				fprintf(stderr, " %u", m.net[k_]);                                 \
			}                                                                          \
			fprintf(stderr, "\n");                                                     \
			assert(0);                                                                 \
		}                                                                                  \
	} while (0)

static void test_start(void)
{
	reset();
	rfc2217_start(&c);
	EXPECT_NET(IAC, TN_WILL, 0, IAC, TN_DO, 0, IAC, TN_WILL, 3, IAC, TN_DO, 3, IAC, TN_WILL,
		   CP);

	/* Подтверждения клиента не вызывают повторных ответов, WILL COM-PORT -> DO */
	clear_net();
	FEED(IAC, TN_DO, 0, IAC, TN_WILL, 0, IAC, TN_DO, 3, IAC, TN_WILL, 3, IAC, TN_DO, CP, IAC,
	     TN_WILL, CP);
	EXPECT_NET(IAC, TN_DO, CP);
}

static void test_iac_data(void)
{
	reset();
	FEED('a', IAC, IAC, 'b', 0x00, 0x0D);
	assert(m.uart_len == 5);
	assert(memcmp(m.uart, "a\xff" "b\x00\x0d", 5) == 0);
	assert(m.net_len == 0);

	const uint8_t raw[] = {1, 0xFF, 2, 0xFF, 0xFF};
	uint8_t out[16];
	size_t used;
	size_t n = rfc2217_escape(raw, sizeof(raw), out, sizeof(out), &used);
	const uint8_t exp[] = {1, 0xFF, 0xFF, 2, 0xFF, 0xFF, 0xFF, 0xFF};

	assert(used == sizeof(raw));
	assert(n == sizeof(exp) && memcmp(out, exp, n) == 0);

	/* Не влезает удвоенный байт: останавливаемся перед ним */
	n = rfc2217_escape(raw, sizeof(raw), out, 2, &used);
	assert(n == 1 && used == 1);
}

static void test_baud(void)
{
	reset();
	FEED(IAC, SB, CP, 1, 0x00, 0x00, 0x25, 0x80, IAC, SE);
	assert(m.set_baud_calls == 1 && m.last_baud == 9600);
	EXPECT_NET(IAC, SB, CP, 101, 0x00, 0x00, 0x25, 0x80, IAC, SE);

	/* Запрос: set_baud не зовётся, ответ текущей скоростью */
	clear_net();
	FEED(IAC, SB, CP, 1, 0, 0, 0, 0, IAC, SE);
	assert(m.set_baud_calls == 1);
	EXPECT_NET(IAC, SB, CP, 101, 0x00, 0x00, 0x25, 0x80, IAC, SE);
}

static void test_parity_mark_rejected(void)
{
	reset();
	FEED(IAC, SB, CP, 3, 4, IAC, SE);
	assert(m.set_format_calls == 0);
	EXPECT_NET(IAC, SB, CP, 103, RFC_PARITY_NONE, IAC, SE);

	clear_net();
	FEED(IAC, SB, CP, 3, RFC_PARITY_EVEN, IAC, SE);
	assert(m.set_format_calls == 1 && m.par == RFC_PARITY_EVEN && m.ds == 8);
	EXPECT_NET(IAC, SB, CP, 103, RFC_PARITY_EVEN, IAC, SE);
}

static void test_control(void)
{
	reset();
	FEED(IAC, SB, CP, 5, 8, IAC, SE); /* DTR on */
	EXPECT_NET(IAC, SB, CP, 105, 8, IAC, SE);

	clear_net();
	FEED(IAC, SB, CP, 5, 10, IAC, SE); /* запрос RTS */
	EXPECT_NET(IAC, SB, CP, 105, 11, IAC, SE);

	clear_net();
	FEED(IAC, SB, CP, 5, 3, IAC, SE); /* hw flow -> none */
	EXPECT_NET(IAC, SB, CP, 105, 1, IAC, SE);

	clear_net();
	FEED(IAC, SB, CP, 5, 5, IAC, SE); /* break on */
	assert(m.break_calls == 1 && m.break_on);
	EXPECT_NET(IAC, SB, CP, 105, 5, IAC, SE);

	clear_net();
	FEED(IAC, SB, CP, 5, 4, IAC, SE); /* запрос break */
	EXPECT_NET(IAC, SB, CP, 105, 5, IAC, SE);
}

static void test_purge_suspend_masks(void)
{
	reset();
	FEED(IAC, SB, CP, 12, 3, IAC, SE);
	assert(m.purge_calls == 1 && m.purge_rx && m.purge_tx);
	EXPECT_NET(IAC, SB, CP, 112, 3, IAC, SE);

	clear_net();
	FEED(IAC, SB, CP, 8, IAC, SE);
	assert(m.suspend_calls == 1 && m.suspended);
	EXPECT_NET(IAC, SB, CP, 108, IAC, SE);

	clear_net();
	FEED(IAC, SB, CP, 11, 0xFF, IAC, IAC, SE); /* маска 0xFF, удвоенная внутри SB */
	EXPECT_NET(IAC, SB, CP, 111, 0xFF, 0xFF, IAC, SE, IAC, SB, CP, 107, 0xB0, IAC, SE);
}

static void test_sb_split(void)
{
	reset();
	const uint8_t a[] = {'x', IAC, SB, CP, 1, 0x00};
	const uint8_t b[] = {0x01, 0xC2, 0x00, IAC, SE, 'y'};

	assert(rfc2217_input(&c, a, sizeof(a)) == sizeof(a));
	assert(m.set_baud_calls == 0);
	assert(rfc2217_input(&c, b, sizeof(b)) == sizeof(b));
	assert(m.set_baud_calls == 1 && m.last_baud == 115200);
	assert(m.uart_len == 2 && m.uart[0] == 'x' && m.uart[1] == 'y');
}

static void test_unknown_option(void)
{
	reset();
	FEED(IAC, TN_DO, 1);
	EXPECT_NET(IAC, TN_WONT, 1);
	clear_net();
	FEED(IAC, TN_DO, 1);
	assert(m.net_len == 0);

	FEED(IAC, TN_WILL, 24);
	EXPECT_NET(IAC, TN_DONT, 24);
}

static void test_linestate(void)
{
	reset();
	rfc2217_notify_linestate(&c, RFC2217_LS_OVERRUN | RFC2217_LS_BREAK);
	assert(m.net_len == 0);

	FEED(IAC, SB, CP, 10, 0xFF, IAC, IAC, SE);
	clear_net();
	rfc2217_notify_linestate(&c, RFC2217_LS_OVERRUN | RFC2217_LS_PARITY | RFC2217_LS_FRAMING |
					     RFC2217_LS_BREAK);
	EXPECT_NET(IAC, SB, CP, 106, 0x1E, IAC, SE);
}

static void test_uart_backpressure(void)
{
	reset();
	m.uart_limit = 3;
	const uint8_t in[] = {'1', '2', '3', '4', '5', IAC, IAC, '6'};
	size_t used = rfc2217_input(&c, in, sizeof(in));

	assert(used == 3);
	assert(m.uart_len == 3);

	/* IAC IAC при полном UART: первый IAC съеден, второй ждёт */
	m.uart_limit = 2;
	used += rfc2217_input(&c, in + used, sizeof(in) - used);
	assert(used == 6);
	assert(m.uart_len == 5);

	m.uart_limit = 100;
	used += rfc2217_input(&c, in + used, sizeof(in) - used);
	assert(used == sizeof(in));
	assert(m.uart_len == 7 && memcmp(m.uart, "12345\xff" "6", 7) == 0);
}

static void test_signature(void)
{
	reset();
	FEED(IAC, SB, CP, 0, IAC, SE);
	const char *sig = "stm32_moxa port 2";
	size_t sl = strlen(sig);

	assert(m.net_len == 4 + sl + 2);
	assert(m.net[3] == 100);
	assert(memcmp(&m.net[4], sig, sl) == 0);
}

int main(void)
{
	test_start();
	test_iac_data();
	test_baud();
	test_parity_mark_rejected();
	test_control();
	test_purge_suspend_masks();
	test_sb_split();
	test_unknown_option();
	test_linestate();
	test_uart_backpressure();
	test_signature();
	printf("rfc2217: all tests passed\n");
	return 0;
}
