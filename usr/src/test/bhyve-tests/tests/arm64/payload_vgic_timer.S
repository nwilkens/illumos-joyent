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
 * 10,000 virtual timer interrupts, one a millisecond, each awaited in WFI
 * (hvc #1 starts the count, hvc #2 ends it).  x25 counts PPI 27, x26 other
 * INTIDs, the last of which is in x27.
 */
#include "payload_common.h"
#include "payload_vgic.h"

#define	NIRQ	10000

	.text
	.globl	start
start:
	adr	x9, gic_vectors
	msr	vbar_el1, x9
	isb
	gic_init
	mov	x9, #GICR_SGI_BASE
	mov	w10, #(1 << 27)
	str	w10, [x9, #0x100]
	mrs	x20, cntfrq_el0
	mov	x9, #1000
	udiv	x21, x20, x9
	mov	x24, #NIRQ
	mov	x25, #0
	mov	x26, #0
	hvc	#1

1:	mrs	x9, cntvct_el0
	add	x9, x9, x21
	msr	cntv_cval_el0, x9
	mov	x9, #1
	msr	cntv_ctl_el0, x9
	isb
	mov	x22, x25
2:	wfi
	msr	daifclr, #2
	isb
	msr	daifset, #2
	cmp	x22, x25
	b.eq	2b
	cmp	x25, x24
	b.lo	1b
	hvc	#2
3:	b	3b

irq_entry:
	mrs	x9, ICC_IAR1_EL1
	cmp	x9, #1023
	b.eq	2f
	cmp	x9, #27
	b.ne	1f
	msr	cntv_ctl_el0, xzr
	add	x25, x25, #1
	msr	ICC_EOIR1_EL1, x9
	eret
1:	add	x26, x26, #1
	mov	x27, x9
	msr	ICC_EOIR1_EL1, x9
2:	eret

#include "payload_vectors.h"
GIC_VECTORS
