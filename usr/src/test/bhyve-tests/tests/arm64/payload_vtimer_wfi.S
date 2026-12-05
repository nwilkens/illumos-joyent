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
 * WFI with no timer armed exits to userspace.  With the virtual (hvc #1) or
 * physical (hvc #2) timer armed for 10 ms, WFI sleeps in the kernel until
 * it expires; x22 is the count before and x23 the ticks until ISTATUS.  A
 * masked timer does not end a WFI, so that WFI exits too (hvc #3).
 */
	.text
	.globl	start
start:
	mrs	x20, cntfrq_el0
	mov	x9, #100
	udiv	x21, x20, x9

	msr	cntv_ctl_el0, xzr
	wfi

	isb
	mrs	x22, cntvct_el0
	msr	cntv_tval_el0, x21
	mov	x9, #1
	msr	cntv_ctl_el0, x9
	isb
1:	wfi
	mrs	x9, cntv_ctl_el0
	tbz	x9, #2, 1b
	isb
	mrs	x23, cntvct_el0
	sub	x23, x23, x22
	msr	cntv_ctl_el0, xzr
	hvc	#1

	isb
	mrs	x22, cntpct_el0
	msr	cntp_tval_el0, x21
	mov	x9, #1
	msr	cntp_ctl_el0, x9
	isb
1:	wfi
	mrs	x9, cntp_ctl_el0
	tbz	x9, #2, 1b
	isb
	mrs	x23, cntpct_el0
	sub	x23, x23, x22
	msr	cntp_ctl_el0, xzr
	hvc	#2

	msr	cntv_tval_el0, x21
	mov	x9, #3
	msr	cntv_ctl_el0, x9
	isb
	wfi
	msr	cntv_ctl_el0, xzr
	hvc	#3
1:	b	1b
