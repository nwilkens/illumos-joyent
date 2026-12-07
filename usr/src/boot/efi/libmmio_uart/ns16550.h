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

#ifndef _MMIO_UART_NS16550_H
#define	_MMIO_UART_NS16550_H

#include <mmio_uart.h>

/*
 * MMIO UART declarations for 16550 compatible UARTs.
 */

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
	uint64_t		ns_addr;
	uint64_t		ns_addr_len;
	uint64_t		ns_frequency;
	uint8_t			ns_reg_shift;	/* stride is 1 << this */
	uint8_t			ns_reg_width;	/* access size in bytes */
	bool			ns_tx_stuck;
} ns16550_info_t;

extern const mmio_uart_ops_t mmio_uart_ns16550_ops;

#ifdef __cplusplus
}
#endif

#endif /* _MMIO_UART_NS16550_H */
