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
 * Code the host writes into guest RAM after the page was mapped must be seen
 * by the guest's instruction fetches.  hvc #1: the page at CODE_ADDR is
 * mapped by a load; the host then writes a function there.  hvc #2: x0 is
 * what it returned.  hvc #3: after the host rewrites it again, the guest
 * makes it coherent itself and calls it.
 */
#define	CODE_ADDR	(MEM_LOC_RAM + 0x9000)

	.text
	.globl	start
start:
	movz	x1, #(CODE_ADDR >> 32), lsl #32
	movk	x1, #(CODE_ADDR & 0xffff)
	ldr	x2, [x1]
	hvc	#1
	mov	x0, #0
	blr	x1
	hvc	#2
	dc	cvau, x1
	dsb	ish
	ic	ivau, x1
	dsb	ish
	isb
	mov	x0, #0
	blr	x1
	hvc	#3
1:	b	1b
