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
 * Poll the guest's physical timer for 1 ms, masked (hvc #1) and then unmasked
 * (hvc #2); the unmasked phase keeps running for another 1 ms after the
 * timer expires.  x20 is CNTFRQ_EL0, x21 the ticks in 1 ms, x22 the count at
 * the start, x23 the ticks until ISTATUS was seen and x25 the final CTL.
 */
	.text
	.globl	start
start:
	mrs	x20, cntfrq_el0
	mov	x9, #1000
	udiv	x21, x20, x9

	isb
	mrs	x22, cntpct_el0
	msr	cntp_tval_el0, x21
	mov	x9, #3				/* ENABLE | IMASK */
	msr	cntp_ctl_el0, x9
	isb
1:	mrs	x9, cntp_ctl_el0
	tbz	x9, #2, 1b
	isb
	mrs	x23, cntpct_el0
	sub	x23, x23, x22
	mrs	x25, cntp_ctl_el0
	msr	cntp_ctl_el0, xzr
	hvc	#1

	isb
	mrs	x22, cntpct_el0
	msr	cntp_tval_el0, x21
	mov	x9, #1				/* ENABLE */
	msr	cntp_ctl_el0, x9
	isb
1:	mrs	x9, cntp_ctl_el0
	tbz	x9, #2, 1b
	isb
	mrs	x23, cntpct_el0
	sub	x23, x23, x22
	add	x24, x23, x21
1:	isb
	mrs	x9, cntpct_el0
	sub	x9, x9, x22
	cmp	x9, x24
	b.lo	1b
	mrs	x25, cntp_ctl_el0
	msr	cntp_ctl_el0, xzr
	hvc	#2
1:	b	1b
