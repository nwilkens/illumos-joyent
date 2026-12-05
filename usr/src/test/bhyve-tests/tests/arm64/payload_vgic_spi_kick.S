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
 * The vCPU spins (hvc #1 to hvc #2) while another host thread pulses SPI 40
 * each time the guest has counted the previous one in x25, which it also
 * stores at MEM_LOC_DATA.  Then, with SPI 41 asserted as a level, the guest
 * takes it once, writes MMIO_TEST_ADDR so the host deasserts it, and spins
 * again (hvc #3); x28 counts SPI 41.  x26 counts other INTIDs, the last of
 * which is in x27.
 */
#include "payload_common.h"
#include "payload_vgic.h"

#define	NIRQ	1000

	.text
	.globl	start
start:
	adr	x9, gic_vectors
	msr	vbar_el1, x9
	isb
	gic_init
	mov	x9, #GICD_BASE
	mov	w10, #(3 << 8)
	str	w10, [x9, #0x104]
	ldr	x11, =MEM_LOC_DATA
	str	xzr, [x11]
	mov	x24, #NIRQ
	mov	x25, #0
	mov	x26, #0
	mov	x28, #0
	mov	x23, #0
	msr	daifclr, #2
	hvc	#1
1:	add	x23, x23, #1
	cmp	x25, x24
	b.lo	1b
	msr	daifset, #2
	hvc	#2

	msr	daifclr, #2
	ldr	x13, =2000000
2:	subs	x13, x13, #1
	b.ne	2b
	msr	daifset, #2
	hvc	#3
3:	b	3b

irq_entry:
	mrs	x9, ICC_IAR1_EL1
	cmp	x9, #1023
	b.eq	4f
	cmp	x9, #40
	b.ne	1f
	add	x25, x25, #1
	str	x25, [x11]
	b	3f
1:	cmp	x9, #41
	b.ne	2f
	add	x28, x28, #1
	mov	x10, #MMIO_TEST_ADDR
	str	w28, [x10]
	b	3f
2:	add	x26, x26, #1
	mov	x27, x9
3:	msr	ICC_EOIR1_EL1, x9
4:	eret

	.ltorg
#include "payload_vectors.h"
GIC_VECTORS
