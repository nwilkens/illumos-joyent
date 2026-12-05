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
 * Accesses at the edges of the vGIC registers.  A load pair, which has no
 * valid syndrome, takes an external abort (case 1).  The rest finish with
 * results in registers (hvc #1):
 *	x1	halfword read of GICD_CTLR (RAZ)
 *	x2	GICR_ISENABLER0 after setting every bit of GICD_ISENABLER0
 *	x3	GICD_ISPENDR31 after GICD_SETSPI_NSR of 5, 1020 and 1023
 *	x4, x5	GICD_ISPENDR1 after GICD_SETSPI_NSR, then GICD_CLRSPI_NSR, of 40
 *	x6	the priority byte of INTID 1019 after writing 0xff
 *	x7	GICD_IPRIORITYR255 (INTIDs 1020-1023) after writing ones
 *	x8	GICD_IROUTER1019 after writing ones
 *	x10	GICD_IROUTER at INTID 1020's place after writing ones
 *	x11	GICD_TYPER after writing zero to it
 *	x12	a register past the last redistributor frame (an MMIO exit)
 *	x13	GICR_ISPENDR0 after GICD_SETSPI_NSR of 5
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
	mov	x15, #GICD_BASE
	mov	x16, #GICR_SGI_BASE

	CASE(1)
1:	ldp	x0, x1, [x15]

	ldrh	w1, [x15]
	mov	w9, #-1
	str	w9, [x15, #0x100]
	ldr	w2, [x16, #0x100]

	mov	w9, #5
	str	w9, [x15, #0x40]
	mov	w9, #1020
	str	w9, [x15, #0x40]
	mov	w9, #1023
	str	w9, [x15, #0x40]
	ldr	w3, [x15, #0x27c]
	ldr	w13, [x16, #0x200]

	mov	w9, #40
	str	w9, [x15, #0x40]
	ldr	w4, [x15, #0x204]
	str	w9, [x15, #0x48]
	ldr	w5, [x15, #0x204]

	add	x14, x15, #0x7fb
	mov	w9, #0xff
	strb	w9, [x14]
	ldrb	w6, [x14]
	add	x14, x15, #0x7fc
	mov	w9, #-1
	str	w9, [x14]
	ldr	w7, [x14]

	mov	x9, #-1
	ldr	x14, =(GICD_BASE + 0x7fd8)
	str	x9, [x14]
	ldr	x8, [x14]
	ldr	x14, =(GICD_BASE + 0x7fe0)
	str	x9, [x14]
	ldr	x10, [x14]

	str	wzr, [x15, #0x4]
	ldr	w11, [x15, #0x4]

	ldr	x14, =(GICR_BASE + GICR_SIZE)
	ldr	w12, [x14]
	hvc	#1
1:	b	1b

irq_entry:
	hvc	#9
	b	.

	.ltorg
GIC_VECTORS
