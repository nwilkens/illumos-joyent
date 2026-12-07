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
 * Copyright 2025 Michael van der Westhuizen
 * Copyright 2026 Edgecast Cloud LLC.
 */

/*
 * Boot "syscalls" for the platform bringup UART.
 */

#include <sys/types.h>
#include <sys/null.h>
#include <sys/bootsvcs.h>
#include <sys/bootinfo.h>

#include "boot_early_uart.h"

#if !defined(_BOOT)
#include <sys/atomic.h>
#include <sys/mman.h>
#include <sys/smp_impldefs.h>
#endif

#define	SBSA_UARTDR			0x00
#define	SBSA_UARTFR			0x18
#define	SBSA_UARTFR_TXFE		(1 << 7)
#define	SBSA_UARTFR_TXFF		(1 << 5)
#define	SBSA_UARTFR_RXFE		(1 << 4)

#define	NS16550_RBR			0
#define	NS16550_THR			0
#define	NS16550_LSR			5
#define	NS16550_LSR_DR			(1 << 0)
#define	NS16550_LSR_THRE		(1 << 5)
#define	NS16550_LSR_TEMT		(1 << 6)

static caddr_t boot_uart_mmio_base = NULL;
static xbi_bsvc_uart_type_t boot_uart_type = XBI_BSVC_UART_NONE;
static uint32_t boot_uart_reg_shift = 0;
static uint32_t boot_uart_reg_width = 1;
static volatile boolean_t boot_uart_stopped = B_FALSE;
static boolean_t boot_uart_tx_stuck = B_FALSE;

#define	BOOT_UART_TX_SPINS		100000

static void
boot_uart_writereg32(uint32_t reg, uint32_t val)
{
	*((volatile uint32_t *)(boot_uart_mmio_base + reg)) = val;
}

static uint32_t
boot_uart_readreg32(uint32_t reg)
{
	return (*((volatile uint32_t *)(boot_uart_mmio_base + reg)));
}

static uint8_t
boot_ns16550_get(uint32_t reg)
{
	caddr_t addr = boot_uart_mmio_base + (reg << boot_uart_reg_shift);

	switch (boot_uart_reg_width) {
	case 4:
		return (*((volatile uint32_t *)addr) & 0xff);
	case 2:
		return (*((volatile uint16_t *)addr) & 0xff);
	default:
		return (*((volatile uint8_t *)addr));
	}
}

static void
boot_ns16550_put(uint32_t reg, uint8_t val)
{
	caddr_t addr = boot_uart_mmio_base + (reg << boot_uart_reg_shift);

	switch (boot_uart_reg_width) {
	case 4:
		*((volatile uint32_t *)addr) = val;
		break;
	case 2:
		*((volatile uint16_t *)addr) = val;
		break;
	default:
		*((volatile uint8_t *)addr) = val;
		break;
	}
}

static void
boot_uart_yield(void)
{
	/*
	 * The "yield" instruction on aarch64 is a no-op when on a non-SMT
	 * CPU (which is basically everything), and the resulting nop is
	 * simply discarded by the frontend (nop is for padding, not for
	 * execution).
	 *
	 * Without the WFxT extension (which gives us the wfet instruction)
	 * the best we can do is an instruction sync barrier.
	 */
	__asm__ volatile("isb sy":::"memory");
}

static boolean_t
boot_ns16550_wait(uint8_t bit)
{
	uint_t spins;

	for (spins = 0; !boot_uart_tx_stuck; spins++) {
		if (boot_ns16550_get(NS16550_LSR) & bit)
			return (B_TRUE);
		if (spins == BOOT_UART_TX_SPINS)
			boot_uart_tx_stuck = B_TRUE;
		boot_uart_yield();
	}
	return (B_FALSE);
}

/*
 * SBSA UART implementation.
 *
 * Arm's SystemReady insists that an SBSA UART is implemented, and most
 * UART implementations are vaguely compatible in that they have compatible
 * data and flags registers for the bits positions we care about.
 */

int
boot_uart_ischar(void)
{
	if (boot_uart_mmio_base == NULL || boot_uart_stopped)
		return (0);

	if (boot_uart_type == XBI_BSVC_UART_NS16550)
		return ((boot_ns16550_get(NS16550_LSR) & NS16550_LSR_DR) != 0);

	return (!(boot_uart_readreg32(SBSA_UARTFR) & SBSA_UARTFR_RXFE));
}

int
boot_uart_getchar(void)
{
	if (boot_uart_mmio_base == NULL || boot_uart_stopped)
		return (0);

	while (!boot_uart_ischar())
		boot_uart_yield();

	if (boot_uart_type == XBI_BSVC_UART_NS16550)
		return (boot_ns16550_get(NS16550_RBR));

	return (boot_uart_readreg32(SBSA_UARTDR) & 0xff);
}

void
boot_uart_putchar(int c)
{
	if (boot_uart_mmio_base == NULL || boot_uart_stopped)
		return;

	if (boot_uart_type != XBI_BSVC_UART_NS16550) {
		while (boot_uart_readreg32(SBSA_UARTFR) & SBSA_UARTFR_TXFF)
			boot_uart_yield();
	}

	if ((c & 0xff) == '\n')
		boot_uart_putchar('\r');

	if (boot_uart_type == XBI_BSVC_UART_NS16550) {
		(void) boot_ns16550_wait(NS16550_LSR_THRE);
		boot_ns16550_put(NS16550_THR, c & 0xff);
		(void) boot_ns16550_wait(NS16550_LSR_TEMT);
		return;
	}

	boot_uart_writereg32(SBSA_UARTDR, c & 0xff);
	while (!(boot_uart_readreg32(SBSA_UARTFR) & SBSA_UARTFR_TXFE))
		boot_uart_yield();
}

#if !defined(_BOOT)
/*
 * Called when the UART's registers move, such as when PCI enumeration
 * reprograms the BAR that decodes them.
 */
void
boot_uart_stop(void)
{
	boot_uart_stopped = B_TRUE;
	membar_producer();
}

/*
 * dboot maps the UART only in the low identity map, which CPUs other than
 * the boot CPU do not have. Give it a kernel mapping when the boot console
 * stays in use after startup.
 */
boolean_t
boot_uart_remap(void)
{
	static boolean_t remapped = B_FALSE;
	caddr_t va;

	if (boot_uart_mmio_base == NULL || boot_uart_stopped)
		return (B_FALSE);
	if (remapped)
		return (B_TRUE);

	va = psm_map_phys((paddr_t)(uintptr_t)boot_uart_mmio_base,
	    MMU_PAGESIZE, PROT_READ | PROT_WRITE);
	if (va == NULL)
		return (B_FALSE);

	boot_uart_mmio_base = va;
	remapped = B_TRUE;
	return (B_TRUE);
}
#endif

/*
 * Boot services initialisation
 */
void
boot_uart_init(struct xboot_info *xbp)
{
	if (xbp == NULL) {
#if defined(_EARLY_DBG_UART) && _EARLY_DBG_UART > 0
		boot_uart_mmio_base = (caddr_t)(EARLY_UART_PA);
		boot_uart_type = (xbi_bsvc_uart_type_t)(EARLY_UART_TYPE);

		switch (boot_uart_type) {
		case XBI_BSVC_UART_PL011:	/* fallthrough */
		case XBI_BSVC_UART_SBSA2X:	/* fallthrough */
		case XBI_BSVC_UART_SBSA:	/* fallthrough */
		case XBI_BSVC_UART_BCM2835:
			break;
		default:
			boot_uart_mmio_base = NULL;
			boot_uart_type = XBI_BSVC_UART_NONE;
			break;
		}

		if (boot_uart_mmio_base == NULL ||
		    boot_uart_type == XBI_BSVC_UART_NONE) {
			boot_uart_mmio_base = NULL;
			boot_uart_type = XBI_BSVC_UART_NONE;
		}
#endif
		return;
	}

	if (xbp->bi_bsvc_uart_mmio_base == 0) {
#if (defined(EARLY_UART_PA) && (EARLY_UART_PA > 0))
		boot_uart_mmio_base = (caddr_t)(EARLY_UART_PA);
#endif
	} else {
		boot_uart_mmio_base = (caddr_t)(xbp->bi_bsvc_uart_mmio_base);
	}

	if (xbp->bi_bsvc_uart_type == XBI_BSVC_UART_NONE) {
#if (defined(EARLY_UART_TYPE) && (EARLY_UART_TYPE != XBI_BSVC_UART_NONE))
		boot_uart_type = (xbi_bsvc_uart_type_t)(EARLY_UART_TYPE);
#endif
	} else {
		boot_uart_type = xbp->bi_bsvc_uart_type;
	}

	if (boot_uart_mmio_base == NULL ||
	    boot_uart_type == XBI_BSVC_UART_NONE) {
		boot_uart_mmio_base = NULL;
		boot_uart_type = XBI_BSVC_UART_NONE;
		return;
	}

	switch (boot_uart_type) {
	case XBI_BSVC_UART_PL011:	/* fallthrough */
	case XBI_BSVC_UART_SBSA2X:	/* fallthrough */
	case XBI_BSVC_UART_SBSA:	/* fallthrough */
	case XBI_BSVC_UART_BCM2835:
		break;
	case XBI_BSVC_UART_NS16550:
		boot_uart_reg_shift = xbp->bi_bsvc_uart_reg_shift;
		boot_uart_reg_width = xbp->bi_bsvc_uart_reg_width;
		if (boot_uart_reg_shift > 3 || (boot_uart_reg_width != 1 &&
		    boot_uart_reg_width != 2 && boot_uart_reg_width != 4) ||
		    boot_uart_reg_width > (1U << boot_uart_reg_shift)) {
			boot_uart_mmio_base = NULL;
			boot_uart_type = XBI_BSVC_UART_NONE;
		}
		break;
	default:
		boot_uart_mmio_base = NULL;
		boot_uart_type = XBI_BSVC_UART_NONE;
		break;
	}
}
