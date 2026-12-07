/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 *
 * A full copy of the text of the CDDL should have accompanied this
 * source.  A copy of the CDDL is also available via the Internet at
 * http://www.illumos.org/license/CDDL.
 */

/*
 * Copyright 2026 Edgecast Cloud LLC.
 */

/*
 * MMIO UART implementation for 16550 compatible UARTs, with the register
 * stride and access width that firmware describes.
 */
#include "ns16550.h"
#include "mmio_uart.h"

#include <bootstrap.h>
#include <stand.h>

#define	NS_RBR		0	/* Receive Buffer (read) */
#define	NS_THR		0	/* Transmit Holding (write) */
#define	NS_DLL		0	/* Divisor Latch LSB (DLAB=1) */
#define	NS_IER		1	/* Interrupt Enable */
#define	NS_DLM		1	/* Divisor Latch MSB (DLAB=1) */
#define	NS_FCR		2	/* FIFO Control (write) */
#define	NS_FCR_ENABLE		0x01
#define	NS_FCR_RX_RESET		0x02
#define	NS_FCR_TX_RESET		0x04
#define	NS_LCR		3	/* Line Control */
#define	NS_LCR_WLS		0x03
#define	NS_LCR_STB		0x04
#define	NS_LCR_PEN		0x08
#define	NS_LCR_EPS		0x10
#define	NS_LCR_SPS		0x20
#define	NS_LCR_DLAB		0x80
#define	NS_MCR		4	/* Modem Control */
#define	NS_MCR_DTR		0x01
#define	NS_MCR_RTS		0x02
#define	NS_LSR		5	/* Line Status */
#define	NS_LSR_DR		0x01
#define	NS_LSR_THRE		0x20
#define	NS_LSR_TEMT		0x40
#define	NS_MSR		6	/* Modem Status */
#define	NS_MSR_DCD		0x80

#define	NS_NREGS	8
#define	NS_DRAIN_SPINS	1000000
#define	NS_TX_SPINS	100000

static uintptr_t
ns16550_addr(const ns16550_info_t *ns, unsigned int reg)
{
	return ((uintptr_t)ns->ns_addr + ((uintptr_t)reg << ns->ns_reg_shift));
}

static uint8_t
ns16550_read(const ns16550_info_t *ns, unsigned int reg)
{
	uintptr_t a = ns16550_addr(ns, reg);

	switch (ns->ns_reg_width) {
	case 4:
		return (*(volatile uint32_t *)a & 0xff);
	case 2:
		return (*(volatile uint16_t *)a & 0xff);
	default:
		return (*(volatile uint8_t *)a);
	}
}

static void
ns16550_write(const ns16550_info_t *ns, unsigned int reg, uint8_t val)
{
	uintptr_t a = ns16550_addr(ns, reg);

	switch (ns->ns_reg_width) {
	case 4:
		*(volatile uint32_t *)a = val;
		break;
	case 2:
		*(volatile uint16_t *)a = val;
		break;
	default:
		*(volatile uint8_t *)a = val;
		break;
	}
}

static void
ns16550_drain(const ns16550_info_t *ns)
{
	unsigned int i;

	for (i = 0; i < NS_DRAIN_SPINS; i++) {
		if (ns16550_read(ns, NS_LSR) & NS_LSR_TEMT)
			break;
	}
}

static bool
ns16550_lcr(const mmio_uart_t *uart, uint8_t *lcrp)
{
	uint8_t lcr = 0;

	switch (uart->mu_data_bits) {
	case MMIO_UART_DATA_BITS_8:
		lcr |= 3;
		break;
	case MMIO_UART_DATA_BITS_7:
		lcr |= 2;
		break;
	case MMIO_UART_DATA_BITS_6:
		lcr |= 1;
		break;
	case MMIO_UART_DATA_BITS_5:
		break;
	default:
		return (false);
	}

	switch (uart->mu_parity) {
	case MMIO_UART_PARITY_NONE:
		break;
	case MMIO_UART_PARITY_ODD:
		lcr |= NS_LCR_PEN;
		break;
	case MMIO_UART_PARITY_EVEN:
		lcr |= NS_LCR_PEN | NS_LCR_EPS;
		break;
	case MMIO_UART_PARITY_MARK:
		lcr |= NS_LCR_PEN | NS_LCR_SPS;
		break;
	case MMIO_UART_PARITY_SPACE:
		lcr |= NS_LCR_PEN | NS_LCR_EPS | NS_LCR_SPS;
		break;
	default:
		return (false);
	}

	/* STB gives 1.5 stop bits with 5 data bits and 2 otherwise. */
	switch (uart->mu_stop_bits) {
	case MMIO_UART_STOP_BITS_1:
		break;
	case MMIO_UART_STOP_BITS_1_5:
		if (uart->mu_data_bits != MMIO_UART_DATA_BITS_5)
			return (false);
		lcr |= NS_LCR_STB;
		break;
	case MMIO_UART_STOP_BITS_2:
		if (uart->mu_data_bits == MMIO_UART_DATA_BITS_5)
			return (false);
		lcr |= NS_LCR_STB;
		break;
	default:
		return (false);
	}

	*lcrp = lcr;
	return (true);
}

static bool
ns16550_setup(void *ctx)
{
	mmio_uart_t	*uart = ctx;
	ns16550_info_t	*ns = uart->mu_ctx;
	uint64_t	divisor = 0;
	uint8_t		lcr;

	if (!ns16550_lcr(uart, &lcr))
		return (false);

	/* Without the input clock the firmware's divisor stays. */
	if (ns->ns_frequency != 0 && uart->mu_speed != 0) {
		if (ns->ns_frequency > UINT32_MAX || uart->mu_speed > UINT32_MAX)
			return (false);
		divisor = (ns->ns_frequency + 8 * uart->mu_speed) /
		    (16 * uart->mu_speed);
		if (divisor == 0 || divisor > 0xffff)
			return (false);
	}

	ns16550_drain(ns);

	if (divisor != 0) {
		ns16550_write(ns, NS_LCR, NS_LCR_DLAB);
		ns16550_write(ns, NS_DLL, divisor & 0xff);
		ns16550_write(ns, NS_DLM, (divisor >> 8) & 0xff);
	}
	ns16550_write(ns, NS_LCR, lcr);

	if (!(uart->mu_flags & MMIO_UART_STDOUT)) {
		ns16550_write(ns, NS_FCR,
		    NS_FCR_ENABLE | NS_FCR_RX_RESET | NS_FCR_TX_RESET);
	}

	ns16550_write(ns, NS_MCR,
	    uart->mu_rtsdtr_off ? 0 : (NS_MCR_DTR | NS_MCR_RTS));

	return (true);
}

static bool
ns16550_config_check(void *ctx, mmio_uart_speed_t speed,
    mmio_uart_data_bits_t dbits, mmio_uart_parity_t parity,
    mmio_uart_stop_bits_t sbits)
{
	mmio_uart_t	*uart = ctx;
	ns16550_info_t	*ns = uart->mu_ctx;
	mmio_uart_t	tmp = *uart;
	uint8_t		lcr;

	if (ns->ns_frequency == 0 && speed != uart->mu_speed)
		return (false);

	tmp.mu_data_bits = dbits;
	tmp.mu_parity = parity;
	tmp.mu_stop_bits = sbits;
	return (ns16550_lcr(&tmp, &lcr));
}

static bool
ns16550_has_carrier(void *ctx)
{
	mmio_uart_t	*uart = ctx;

	return ((ns16550_read(uart->mu_ctx, NS_MSR) & NS_MSR_DCD) != 0);
}

static void
ns16550_putchar(void *ctx, int c)
{
	mmio_uart_t	*uart = ctx;
	ns16550_info_t	*ns = uart->mu_ctx;
	uint_t		spins;

	for (spins = 0; !ns->ns_tx_stuck &&
	    !(ns16550_read(ns, NS_LSR) & NS_LSR_THRE); spins++) {
		if (spins == NS_TX_SPINS)
			ns->ns_tx_stuck = true;
	}
	ns16550_write(ns, NS_THR, (uint8_t)(c & 0xff));
}

static int
ns16550_ischar(void *ctx)
{
	mmio_uart_t	*uart = ctx;

	return ((ns16550_read(uart->mu_ctx, NS_LSR) & NS_LSR_DR) ? 1 : 0);
}

static int
ns16550_getchar(void *ctx)
{
	mmio_uart_t	*uart = ctx;

	if (ns16550_ischar(ctx) == 0)
		return (-1);

	return ((int)ns16550_read(uart->mu_ctx, NS_RBR));
}

static int
ns16550_getspeed(void *ctx)
{
	mmio_uart_t	*uart = ctx;

	return (uart->mu_speed);
}

static void
ns16550_devinfo(void *ctx)
{
	mmio_uart_t	*uart = ctx;
	ns16550_info_t	*ns = uart->mu_ctx;

	printf("\tmmio %#lx", ns->ns_addr);
}

static int
ns16550_make_tty_hook(void *ctx)
{
	mmio_uart_t	*uart = ctx;
	ns16550_info_t	*ns = uart->mu_ctx;
	uint8_t		lcr;

	if (ns->ns_addr == 0 || ns->ns_reg_shift > 3)
		return (-1);
	if (ns->ns_reg_width != 1 && ns->ns_reg_width != 2 &&
	    ns->ns_reg_width != 4)
		return (-1);
	if (ns->ns_reg_width > (1U << ns->ns_reg_shift))
		return (-1);
	if (ns->ns_addr_len < ((uint64_t)NS_NREGS << ns->ns_reg_shift))
		return (-1);

	ns16550_write(ns, NS_IER, 0);

	if (uart->mu_flags & MMIO_UART_CONFIG_FROM_HW) {
		lcr = ns16550_read(ns, NS_LCR);
		uart->mu_data_bits = MMIO_UART_DATA_BITS_5 + (lcr & NS_LCR_WLS);
		if (!(lcr & NS_LCR_PEN))
			uart->mu_parity = MMIO_UART_PARITY_NONE;
		else if (lcr & NS_LCR_SPS)
			uart->mu_parity = (lcr & NS_LCR_EPS) ?
			    MMIO_UART_PARITY_SPACE : MMIO_UART_PARITY_MARK;
		else
			uart->mu_parity = (lcr & NS_LCR_EPS) ?
			    MMIO_UART_PARITY_EVEN : MMIO_UART_PARITY_ODD;
		if (!(lcr & NS_LCR_STB))
			uart->mu_stop_bits = MMIO_UART_STOP_BITS_1;
		else if ((lcr & NS_LCR_WLS) == 0)
			uart->mu_stop_bits = MMIO_UART_STOP_BITS_1_5;
		else
			uart->mu_stop_bits = MMIO_UART_STOP_BITS_2;
		uart->mu_ignore_cd = true;
		uart->mu_rtsdtr_off = (ns16550_read(ns, NS_MCR) &
		    (NS_MCR_DTR | NS_MCR_RTS)) != (NS_MCR_DTR | NS_MCR_RTS);
	}

	if (uart->mu_speed == 0)
		uart->mu_speed = MMIO_UART_DEFAULT_COMSPEED;

	return (0);
}

static int
ns16550_no_set(struct env_var *ev __attribute((unused)),
    int flags __attribute((unused)), const void *value __attribute((unused)))
{
	return (CMD_OK);
}

static void
ns16550_setenv(struct console *cp, const char *suffix, const char *fmt,
    unsigned long long val)
{
	char name[50];
	char value[30];

	snprintf(name, sizeof (name), "%s-%s", cp->c_name, suffix);
	snprintf(value, sizeof (value), fmt, val);
	unsetenv(name);
	env_setenv(name, EV_VOLATILE, value, ns16550_no_set, env_nounset);
}

static void
ns16550_set_environment(void *ctx)
{
	struct console	*cp = ctx;
	mmio_uart_t	*uart = cp->c_private;
	ns16550_info_t	*ns = uart->mu_ctx;

	ns16550_setenv(cp, "mmio-base", "0x%llx", ns->ns_addr);
	ns16550_setenv(cp, "mmio-size", "0x%llx", ns->ns_addr_len);
	ns16550_setenv(cp, "clock-frequency", "%llu", ns->ns_frequency);
	ns16550_setenv(cp, "reg-shift", "%llu", ns->ns_reg_shift);
	ns16550_setenv(cp, "io-width", "%llu", ns->ns_reg_width);
}

const mmio_uart_ops_t mmio_uart_ns16550_ops = {
	.op_setup		= ns16550_setup,
	.op_config_check	= ns16550_config_check,
	.op_has_carrier		= ns16550_has_carrier,
	.op_putchar		= ns16550_putchar,
	.op_getchar		= ns16550_getchar,
	.op_ischar		= ns16550_ischar,
	.op_getspeed		= ns16550_getspeed,
	.op_devinfo		= ns16550_devinfo,
	.op_make_tty_hook	= ns16550_make_tty_hook,
	.op_set_environment	= ns16550_set_environment,
};
