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
 * Eight vCPUs, each busy in its own way when the host destroys the VM:
 * vCPU 0 reads vCPU 3's pending SGIs and asks after vCPU 7, vCPUs 1 and 2
 * send SGIs to all but themselves, 3 and 4 wait for interrupts, 5 spins, 6
 * starts vCPU 7 over and over, and vCPU 7 turns itself off each time.
 */
#include "payload_common.h"
#include "payload_vgic.h"
#include "payload_smp.h"

#define	FRAME3_SGI	(GICR_BASE + 3 * 0x20000 + 0x10000)

	.macro	cpu_init
	adr	x0, gic_vectors
	msr	vbar_el1, x0
	isb
	gic_init_cpu x19
	smp_slot x28, x19
	ldr	x20, =SMP_CTL
	msr	daifclr, #2
	.endm

	.text
	.globl	start
start:
	mov	x19, #0
	cpu_init
	adr	x23, secondary
	mov	x21, #1
1:	smp_aff	x24, x21
	psci_cpu_on x24, x23, #0
	expect	0, 1
	add	x21, x21, #1
	cmp	x21, #7
	b.lo	1b
	ldr	x23, =FRAME3_SGI
	mov	x24, #7
2:	ldr	w0, [x23, #0x200]
	psci_aff_info x24, #0
	b	2b

secondary:
	smp_cpuid x19
	cmp	x19, #7
	b.ne	1f
	ldr	w0, =PSCI_CPU_OFF_FN
	hvc	#0
	smp_fail 7, x0
1:	cpu_init
	cmp	x19, #2
	b.ls	storm
	cmp	x19, #4
	b.ls	idle
	cmp	x19, #5
	b.eq	spin
	adr	x23, secondary
	mov	x24, #7
2:	psci_cpu_on x24, x23, #0
	b	2b

storm:
	ldr	x24, =((1 << 24) | SGI1R_IRM)
1:	msr	ICC_SGI1R_EL1, x24
	b	1b
idle:
	wfi
	b	idle
spin:
	b	spin

	.ltorg
SMP_ROUTINES
#include "payload_vectors.h"
GIC_VECTORS
