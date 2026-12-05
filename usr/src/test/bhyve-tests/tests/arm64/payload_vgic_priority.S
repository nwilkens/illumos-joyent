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
 * Eight SPIs pending at once, more than the list registers hold, are taken
 * in priority order.  SPIs 32-39, made pending by the guest through
 * GICD_ISPENDR1, are logged at MEM_LOC_DATA (hvc #1); SPIs 40-47, pulsed by
 * the host while the vCPU is stopped, at MEM_LOC_DATA + 0x20 (hvc #2).  The
 * second set's priorities differ only below bit 5.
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
	mov	w10, #0xffff
	str	w10, [x12, #0x104]
	adr	x13, prios
	ldr	w10, [x13]
	str	w10, [x12, #0x420]
	ldr	w10, [x13, #4]
	str	w10, [x12, #0x424]
	ldr	w10, [x13, #8]
	str	w10, [x12, #0x428]
	ldr	w10, [x13, #12]
	str	w10, [x12, #0x42c]
	ldr	x11, =MEM_LOC_DATA
	mov	x25, #0

	mov	w10, #0xff
	str	w10, [x12, #0x204]
	mov	x24, #8
	bl	take
	hvc	#1
	mov	x24, #16
	bl	take
	hvc	#2
1:	b	1b

/* Take interrupts until x25 reaches x24, or give up. */
take:
	ldr	x14, =50000000
	msr	daifclr, #2
1:	cmp	x25, x24
	b.hs	2f
	subs	x14, x14, #1
	b.ne	1b
2:	msr	daifset, #2
	ret

irq_entry:
	mrs	x10, ICC_IAR1_EL1
	cmp	x10, #1023
	b.eq	1f
	cmp	x25, #16
	b.hs	2f
	str	w10, [x11, x25, lsl #2]
	add	x25, x25, #1
2:	msr	ICC_EOIR1_EL1, x10
1:	eret

	.balign	4
prios:
	.byte	0xa0, 0x20, 0xe0, 0x40, 0x80, 0x00, 0xc0, 0x60
	.byte	0x58, 0x18, 0x98, 0x38, 0xd8, 0x08, 0x78, 0xb8

	.ltorg
#include "payload_vectors.h"
GIC_VECTORS
