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
 * Two roles, by CTL_ROLE.  In ROLE_STORM, every vCPU (CTL_NCPU of them)
 * sends SGI 1 to all but itself and then to Aff0 0-15 of Aff1 0, counting
 * the sends in SL_SENT, until the host sets CTL_STOP.  In ROLE_COUNT, vCPU 0
 * starts all vCPUs but the last, which stays off, and sends SGI 2 to vCPU 1
 * NSGI times, each after vCPU 1 has taken the previous one; then it sets
 * CTL_DONE and waits for CTL_STOP.  The other vCPUs wait for interrupts.
 * vCPU 0 powers the VM off at the end.
 */
#include "payload_common.h"
#include "payload_vgic.h"
#include "payload_smp.h"

#define	ROLE_STORM	0
#define	ROLE_COUNT	1
#define	NSGI		1000

	.macro	cpu_init
	adr	x0, gic_vectors
	msr	vbar_el1, x0
	isb
	gic_init_cpu x19
	smp_slot x28, x19
	ldr	x20, =SMP_CTL
	ldr	x27, [x20, #(CTL_ROLE * 8)]
	mov	x0, #1
	str	x0, [x28, #(SL_READY * 8)]
	msr	daifclr, #2
	.endm

	.text
	.globl	start
start:
	mov	x19, #0
	cpu_init
	ldr	x26, [x20, #(CTL_NCPU * 8)]
	cmp	x27, #ROLE_COUNT
	b.ne	1f
	sub	x26, x26, #1
1:	adr	x23, secondary
	mov	x21, #1
2:	cmp	x21, x26
	b.hs	3f
	smp_aff	x24, x21
	psci_cpu_on x24, x23, #0
	expect	0, 1
	add	x21, x21, #1
	b	2b
3:	cmp	x27, #ROLE_COUNT
	b.ne	storm

	mov	x21, #1
	smp_slot x24, x21
	mov	x21, #0
4:	ldr	x0, =((2 << 24) | (1 << 1))
	msr	ICC_SGI1R_EL1, x0
	isb
	add	x21, x21, #1
	smp_deadline x22, 10
5:	ldr	x0, [x24, #((SL_SGI + 2) * 8)]
	cmp	x0, x21
	b.eq	6f
	smp_expired x22, timeout2
	b	5b
6:	cmp	x21, #NSGI
	b.lo	4b
	mov	x0, #1
	str	x0, [x20, #(CTL_DONE * 8)]
7:	ldr	x0, [x20, #(CTL_STOP * 8)]
	cbz	x0, 7b
	b	smp_system_off

timeout2:
	smp_fail 2, x21

secondary:
	smp_cpuid x19
	cpu_init
	cmp	x27, #ROLE_COUNT
	b.ne	storm
1:	wfi
	b	1b

storm:
	ldr	x24, =((1 << 24) | SGI1R_IRM)
	ldr	x25, =((1 << 24) | 0xffff)
1:	msr	ICC_SGI1R_EL1, x24
	msr	ICC_SGI1R_EL1, x25
	ldr	x0, [x28, #(SL_SENT * 8)]
	add	x0, x0, #2
	str	x0, [x28, #(SL_SENT * 8)]
	ldr	x0, [x20, #(CTL_STOP * 8)]
	cbz	x0, 1b
	cbnz	x19, 2f
	smp_delay_ms 10
	b	smp_system_off
2:	msr	daifset, #2
3:	b	3b

	.ltorg
SMP_ROUTINES
#include "payload_vectors.h"
GIC_VECTORS
