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
 * One payload for three VMs, chosen by x0.  VM A (x0 = 1) enables SPI 50,
 * makes it pending and masks every priority, so it sits in a list register
 * when the vCPU exits (hvc #1).  VM B (x0 = 2), run next on the same CPU,
 * reads its own CPU interface and distributor into x1-x7 and then a register
 * past its one redistributor frame, which must exit to userspace (hvc #2).
 * VM C (x0 = 3) has no vGIC: its accesses to the GIC addresses exit to
 * userspace, and its CPU interface has nothing pending (hvc #3).
 */
#include "payload_common.h"
#include "payload_vgic.h"

	.text
	.globl	start
start:
	adr	x9, gic_vectors
	msr	vbar_el1, x9
	isb
	cmp	x0, #2
	b.eq	vm_b
	b.hi	vm_c

	gic_init
	mov	x12, #GICD_BASE
	mov	w10, #0x10
	strb	w10, [x12, #0x432]
	mov	w10, #(1 << 18)
	str	w10, [x12, #0x104]
	msr	ICC_PMR_EL1, xzr
	isb
	str	w10, [x12, #0x204]
	ldr	w1, [x12, #0x204]
	msr	daifclr, #2
	isb
	hvc	#1
1:	b	1b

vm_b:
	gic_init
	msr	daifclr, #2
	isb
	msr	daifset, #2
	mrs	x1, ICC_HPPIR1_EL1
	mrs	x2, ICC_IAR1_EL1
	mrs	x3, ICC_RPR_EL1
	mov	x12, #GICD_BASE
	ldr	w4, [x12, #0x204]
	ldr	w5, [x12, #0x104]
	ldrb	w6, [x12, #0x432]
	ldr	x13, =(GICR_BASE + GICR_SIZE)
	ldr	w7, [x13]
	hvc	#2
1:	b	1b

vm_c:
	mov	x12, #GICD_BASE
	ldr	w1, [x12]
	mov	x13, #GICR_BASE
	ldr	w2, [x13, #0x8]
	mrs	x3, ICC_IAR1_EL1
	mrs	x4, ICC_HPPIR1_EL1
	mov	x10, #(1 << 24)
	orr	x10, x10, #1
	msr	ICC_SGI1R_EL1, x10
	isb
	msr	daifclr, #2
	isb
	msr	daifset, #2
	hvc	#3
1:	b	1b

irq_entry:
	mrs	x9, ICC_IAR1_EL1
	add	x8, x8, #1
	msr	ICC_EOIR1_EL1, x9
	eret

	.ltorg
#include "payload_vectors.h"
GIC_VECTORS
