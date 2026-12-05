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
 * WFI with IRQs masked, no timer armed and SPI 42 enabled sleeps until the
 * host pulses SPI 42 (hvc #1; x23 counts WFIs).  Then, with SPI 42 below the
 * priority mask, WFI sleeps through a pulse until the virtual timer (PPI 27,
 * 300 ms) wakes it; x21 is the ticks slept, x24 ICC_HPPIR1_EL1 after PPI 27
 * is handled, and SPI 42 is taken once the mask is raised (hvc #2).  x25 and
 * x26 count SPI 42 and PPI 27, x28 logs INTIDs a byte each, newest lowest.
 */
#include "payload_common.h"
#include "payload_vgic.h"

	.text
	.globl	start
start:
	adr	x9, gic_vectors
	msr	vbar_el1, x9
	isb
	gic_init
	mov	x12, #GICD_BASE
	mov	w10, #(1 << 10)
	str	w10, [x12, #0x104]
	mov	x23, #0
	mov	x25, #0
	mov	x26, #0
	mov	x27, #0
	mov	x28, #0

1:	add	x23, x23, #1
	wfi
	msr	daifclr, #2
	isb
	msr	daifset, #2
	cbz	x25, 1b
	hvc	#1

	mov	x10, #0x40
	msr	ICC_PMR_EL1, x10
	mov	w10, #0x80
	strb	w10, [x12, #0x42a]
	mov	x9, #GICR_SGI_BASE
	mov	w10, #(1 << 27)
	str	w10, [x9, #0x100]
	mrs	x19, cntfrq_el0
	mov	x9, #10
	udiv	x9, x19, x9
	mov	x10, #3
	mul	x9, x9, x10
	mrs	x22, cntvct_el0
	add	x9, x9, x22
	msr	cntv_cval_el0, x9
	mov	x9, #1
	msr	cntv_ctl_el0, x9
	isb
2:	wfi
	msr	daifclr, #2
	isb
	msr	daifset, #2
	cbz	x26, 2b
	mrs	x21, cntvct_el0
	sub	x21, x21, x22
	mrs	x24, ICC_HPPIR1_EL1
	mov	x10, #0xff
	msr	ICC_PMR_EL1, x10
	isb
	msr	daifclr, #2
	isb
	msr	daifset, #2
	hvc	#2
3:	b	3b

irq_entry:
	mrs	x9, ICC_IAR1_EL1
	cmp	x9, #1023
	b.eq	4f
	orr	x28, x9, x28, lsl #8
	cmp	x9, #42
	b.ne	1f
	add	x25, x25, #1
	b	3f
1:	cmp	x9, #27
	b.ne	2f
	msr	cntv_ctl_el0, xzr
	add	x26, x26, #1
	b	3f
2:	mov	x27, x9
3:	msr	ICC_EOIR1_EL1, x9
4:	eret

#include "payload_vectors.h"
GIC_VECTORS
