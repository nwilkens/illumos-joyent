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
#include "payload_vectors.h"

#define	CASE(n)		mov x18, n; adr x19, 1f

	.text
	.globl	start
start:
	adr	x0, vectors
	msr	vbar_el1, x0
	isb
	mov	x9, #-1

	CASE(1)
1:	mrs	x0, s3_0_c15_c2_0		/* IMPLEMENTATION DEFINED */
	CASE(2)
1:	msr	s3_0_c15_c2_0, x9
	CASE(3)
1:	msr	s3_0_c10_c5_0, x9		/* MPAM1_EL1 */
	CASE(4)
1:	msr	s3_0_c10_c5_1, x9		/* MPAM0_EL1 */
	CASE(5)
1:	mrs	x0, s3_0_c10_c5_0		/* MPAM1_EL1 */
	CASE(6)
1:	mrs	x0, s3_0_c10_c4_4		/* MPAMIDR_EL1 */
	mov	x0, #7				/* PMCR_EL0.{E,P,C} */
	CASE(7)
1:	msr	pmcr_el0, x0
	CASE(8)
1:	mrs	x0, pmccntr_el0
	CASE(9)
1:	mrs	x0, dbgbvr2_el1
	CASE(10)
1:	mrs	x0, s3_3_c14_c0_5		/* CNTPCTSS_EL0 */
	mov	x0, #-1				/* a deadline that never passes */
	CASE(11)
1:	.inst	0xd5031000			/* wfit x0 */

	mov	x0, #0x330000			/* CPACR_EL1.{FPEN,ZEN} = 3 */
	msr	cpacr_el1, x0
	isb
	CASE(12)
1:	.inst	0x2518e3e0			/* ptrue p0.b */

	mrs	x10, sctlr_el1
	orr	x11, x10, #(1 << 31)		/* SCTLR_EL1.EnIA */
	msr	sctlr_el1, x11
	isb
	CASE(13)
1:	.inst	0xdac10020			/* pacia x0, x1 */
	msr	sctlr_el1, x10
	isb

	/* At EL0: SVE, then SVC back to EL1 at 3f. */
	adr	x28, 3f
	adr	x0, el0_code
	msr	elr_el1, x0
	mov	x0, #0x3c0			/* EL0t, DAIF masked */
	msr	spsr_el1, x0
	mov	x18, #14
	adr	x19, el0_code
	eret
3:
	/* EL1t: the current EL with SP0 vector */
	msr	spsel, #0
	CASE(16)
1:	mrs	x0, s3_0_c15_c2_0
	msr	spsel, #1

	/* Registers that read as zero and ignore writes, or are emulated */
	msr	actlr_el1, x9
	mrs	x0, actlr_el1
	msr	dbgbvr0_el1, x9
	mrs	x1, dbgbvr0_el1
	mrs	x2, oslsr_el1
	msr	oslar_el1, xzr
	mrs	x3, oslsr_el1
	mov	x4, #2
	msr	csselr_el1, x4
	mrs	x4, csselr_el1
	msr	mdscr_el1, x9
	mrs	x5, mdscr_el1
	mrs	x6, ctr_el0
	mrs	x7, clidr_el1
	msr	csselr_el1, xzr
	isb
	mrs	x8, ccsidr_el1
	dc	isw, xzr
	dc	csw, xzr
	dc	cisw, xzr
	mov	x10, #1
	hvc	#1
1:	b	1b

el0_code:
	.inst	0x2518e3e0			/* ptrue p0.b */
	mov	x18, #15
	adr	x19, 1f
1:	svc	#0
1:	b	1b
