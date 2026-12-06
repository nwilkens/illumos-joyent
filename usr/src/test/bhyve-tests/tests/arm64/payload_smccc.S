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
 * SMCCC calls answered by the vmm: results in x10-x17 and x24-x27.  Then
 * PSCI_VERSION through HVC #0, which the vmm also answers, into x19, and
 * calls that must exit to userspace, in order.
 */
#define	FID(r, hi, lo)	movz r, hi, lsl 16; movk r, lo

	.text
	.globl	start
start:
	FID(x0, 0x8000, 0x0000)			/* SMCCC_VERSION */
	mov	x1, #0x1111
	mov	x2, #0x2222
	mov	x3, #0x3333
	hvc	#0
	mov	x10, x0
	orr	x11, x1, x2
	orr	x11, x11, x3

	FID(x0, 0x8000, 0x0000)			/* SMCCC_VERSION by SMC */
	smc	#0
	mov	x12, x0

	FID(x0, 0x8000, 0x0001)			/* SMCCC_ARCH_FEATURES */
	FID(x1, 0x8000, 0x0001)
	hvc	#0
	mov	x13, x0
	FID(x0, 0x8000, 0x0001)
	FID(x1, 0x8000, 0x8000)			/* WORKAROUND_1 */
	hvc	#0
	mov	x14, x0
	FID(x0, 0x8000, 0x0001)
	FID(x1, 0x8000, 0x7fff)			/* WORKAROUND_2 */
	hvc	#0
	mov	x15, x0
	FID(x0, 0x8000, 0x0001)
	FID(x1, 0x8000, 0x3fff)			/* WORKAROUND_3 */
	hvc	#0
	mov	x16, x0
	FID(x0, 0x8000, 0x0001)
	FID(x1, 0x8000, 0x0002)			/* SOC_ID */
	hvc	#0
	mov	x17, x0
	FID(x0, 0x8000, 0x0001)
	FID(x1, 0x8400, 0x0000)			/* PSCI_VERSION */
	hvc	#0
	mov	x24, x0
	FID(x0, 0x8000, 0x8000)			/* call WORKAROUND_1 */
	hvc	#0
	mov	x25, x0
	FID(x0, 0x8000, 0x3fff)			/* call WORKAROUND_3 */
	hvc	#0
	mov	x26, x0
	FID(x0, 0x8000, 0xff00)			/* unknown architecture call */
	hvc	#0
	mov	x27, x0
	hvc	#1

	FID(x0, 0x8400, 0x0000)			/* PSCI_VERSION */
	hvc	#0
	mov	x19, x0
	FID(x0, 0x8400, 0x0000)			/* PSCI by SMC: exits */
	smc	#0
	mov	x10, x0
	mov	x0, #1				/* yielding call: exits */
	smc	#0
	FID(x0, 0x8000, 0x0000)			/* SMC #1: exits */
	smc	#1
	FID(x0, 0x8000, 0x0000)			/* HVC #2: exits */
	hvc	#2
	hvc	#3
1:	b	1b
