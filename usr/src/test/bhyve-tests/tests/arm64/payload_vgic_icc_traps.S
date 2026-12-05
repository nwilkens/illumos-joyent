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
 * EL2 interrupt controller registers are undefined at EL1 (cases 1-5).  Then
 * (hvc #1): SGI writes that address nothing must raise nothing (x1 counts
 * interrupts taken), an SGI to this vCPU is taken (x2 its INTID, x3 the
 * count), x4 is ICC_SRE_EL1, x5 ICC_IAR0_EL1 and x6 ICC_CTLR_EL1.
 */
#include "payload_common.h"
#include "payload_vgic.h"
#include "payload_vectors.h"

#define	CASE(n)		mov x18, n; adr x19, 1f

	.text
	.globl	start
start:
	adr	x9, gic_vectors
	msr	vbar_el1, x9
	isb
	mov	x11, #-1

	CASE(1)
1:	mrs	x0, ICC_SGI1R_EL1
	CASE(2)
1:	mrs	x0, ICH_VTR_EL2
	CASE(3)
1:	mrs	x0, ICC_SRE_EL2
	CASE(4)
1:	msr	ICH_HCR_EL2, x11
	CASE(5)
1:	mrs	x0, ICC_IGRPEN1_EL3

	gic_init
	mov	x25, #0
	mov	x26, #0

	/* SGI 1 to this vCPU through Group 0 and the other security state */
	mov	x10, #(1 << 24)
	orr	x10, x10, #1
	msr	ICC_SGI0R_EL1, x10
	msr	ICC_ASGI1R_EL1, x10
	/* SGI 2 to every other vCPU; there are none. */
	mov	x10, #(2 << 24)
	orr	x10, x10, #(1 << 40)
	msr	ICC_SGI1R_EL1, x10
	/* SGI 4 to range selector 1, Aff1 1, and Aff2 1 */
	mov	x10, #(4 << 24)
	orr	x10, x10, #1
	orr	x12, x10, #(1 << 44)
	msr	ICC_SGI1R_EL1, x12
	orr	x12, x10, #(1 << 16)
	msr	ICC_SGI1R_EL1, x12
	orr	x12, x10, #(1 << 32)
	msr	ICC_SGI1R_EL1, x12
	isb
	msr	daifclr, #2
	isb
	msr	daifset, #2
	mov	x1, x25

	mov	x10, #(3 << 24)
	orr	x10, x10, #1
	msr	ICC_SGI1R_EL1, x10
	isb
	msr	daifclr, #2
	isb
	msr	daifset, #2
	mov	x2, x26
	mov	x3, x25
	mrs	x4, ICC_SRE_EL1
	mrs	x5, ICC_IAR0_EL1
	mrs	x6, ICC_CTLR_EL1
	hvc	#1
1:	b	1b

irq_entry:
	mrs	x9, ICC_IAR1_EL1
	cmp	x9, #1023
	b.eq	1f
	add	x25, x25, #1
	mov	x26, x9
	msr	ICC_EOIR1_EL1, x9
1:	eret

GIC_VECTORS
