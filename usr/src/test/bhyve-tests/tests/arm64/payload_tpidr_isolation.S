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

#include "payload_common.h"

/*
 * Load hostile values into the registers the host shares with the guest,
 * leave through an MMIO exit and an HVC exit, and repeat.
 */
	.text
	.globl	start
start:
	movz	x0, #0xdead, lsl #16
	add	x4, x0, #1
	add	x5, x0, #2
	add	x6, x0, #3
	msr	tpidr_el1, x0
	msr	tpidr_el0, x4
	msr	tpidrro_el0, x5
	msr	sp_el0, x6
	mov	x1, #MMIO_TEST_ADDR
	str	x0, [x1]
	mrs	x3, tpidr_el1
	hvc	#0
	b	start
