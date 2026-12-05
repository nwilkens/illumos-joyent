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
 * vCPU 0 checks PSCI arguments that name no vCPU or no entry point, starts
 * every other vCPU (CTL_NCPU in all), waits for each to check in, has them
 * all turn themselves off, starts vCPU 1 again and powers the VM off.  Each
 * secondary records its context ID and the MPIDR_EL1, VBAR_EL1 and SCTLR_EL1
 * it starts with, counts its starts in SL_READY, then dirties VBAR_EL1 so a
 * second start shows whether the vCPU was reset.
 */
#include "payload_common.h"
#include "payload_vgic.h"
#include "payload_smp.h"

	.text
	.globl	start
start:
	ldr	x20, =SMP_CTL
	ldr	x19, [x20, #(CTL_NCPU * 8)]
	adr	x23, secondary
	smp_cpuid x0
	expect	0, 1

	ldr	w0, =PSCI_VERSION_FN
	hvc	#0
	expect	0x10000, 2
	ldr	w0, =PSCI_FEATURES_FN
	ldr	w1, =PSCI_CPU_ON_FN
	hvc	#0
	expect	0, 3
	ldr	w0, =PSCI_FEATURES_FN
	ldr	w1, =0xc400000e
	hvc	#0
	expect	-1, 4

	/* Targets that name no vCPU */
	smp_aff	x24, x19
	psci_cpu_on x24, x23, #0
	expect	-2, 5
	mov	x24, #0x10
	psci_cpu_on x24, x23, #0
	expect	-2, 6
	mov	x24, #0x10000
	psci_cpu_on x24, x23, #0
	expect	-2, 7
	mov	x24, #0x100000000
	psci_cpu_on x24, x23, #0
	expect	-2, 8
	mov	x24, #0x80000000
	psci_cpu_on x24, x23, #0
	expect	-2, 9
	mov	x24, #0x1000000
	psci_cpu_on x24, x23, #0
	expect	-2, 10

	/* Entry points that are not instruction addresses in the IPA space */
	mov	x24, #1
	add	x25, x23, #2
	psci_cpu_on x24, x25, #0
	expect	-9, 11
	mov	x25, #-4096
	psci_cpu_on x24, x25, #0
	expect	-9, 12

	psci_aff_info x24, #0
	expect	1, 13
	psci_aff_info x24, #1
	expect	-2, 14
	/* The SMC32 form ignores the upper halves: this names vCPU 0, ON. */
	ldr	w0, =PSCI_AFF_INFO32_FN
	mov	x1, #-1
	lsl	x1, x1, #32
	mov	x2, x1
	hvc	#0
	expect	0, 15

	/* Start every vCPU */
	mov	x21, #1
1:	cmp	x21, x19
	b.hs	2f
	smp_aff	x24, x21
	ldr	x25, =0xc0de0000
	orr	x25, x25, x21
	psci_cpu_on x24, x23, x25
	expect	0, 16
	add	x21, x21, #1
	b	1b
2:
	mov	x24, #1
	psci_cpu_on x24, x23, #0
	mov	x14, #-4
	cmp	x0, x14
	b.eq	3f
	mov	x14, #-5
	cmp	x0, x14
	b.eq	3f
	smp_fail 17, x0
3:
	/* Wait for each to check in */
	smp_deadline x22, 120
	mov	x21, #1
4:	cmp	x21, x19
	b.hs	6f
	smp_slot x25, x21
5:	ldr	x0, [x25, #(SL_READY * 8)]
	cbnz	x0, 51f
	smp_expired x22, timeout18
	b	5b
51:	smp_aff	x24, x21
	psci_aff_info x24, #0
	expect	0, 19
	add	x21, x21, #1
	b	4b
6:
	/* Turn them all off */
	mov	x0, #1
	str	x0, [x20, #(CTL_PHASE * 8)]
	smp_deadline x22, 120
	mov	x21, #1
7:	cmp	x21, x19
	b.hs	9f
	smp_aff	x24, x21
8:	psci_aff_info x24, #0
	cmp	x0, #1
	b.eq	81f
	expect	0, 20
	smp_expired x22, timeout21
	b	8b
81:	add	x21, x21, #1
	b	7b
9:
	/* vCPU 1 starts again from reset */
	mov	x24, #1
	ldr	x25, =0xbeef
	psci_cpu_on x24, x23, x25
	expect	0, 22
	mov	x21, #1
	smp_slot x25, x21
	smp_deadline x22, 60
10:	ldr	x0, [x25, #(SL_READY * 8)]
	cmp	x0, #2
	b.eq	11f
	smp_expired x22, timeout23
	b	10b
11:	psci_aff_info x24, #0
	cmp	x0, #1
	b.eq	12f
	smp_expired x22, timeout23
	b	11b
12:	mov	x0, #1
	str	x0, [x20, #(CTL_DONE * 8)]
	b	smp_system_off

timeout18:
	smp_fail 18, x21
timeout21:
	smp_fail 21, x21
timeout23:
	smp_fail 23, x0

secondary:
	smp_cpuid x19
	smp_slot x28, x19
	str	x0, [x28, #(SL_CTXID * 8)]
	mrs	x1, mpidr_el1
	str	x1, [x28, #(SL_MPIDR * 8)]
	mrs	x1, vbar_el1
	str	x1, [x28, #(SL_VBAR * 8)]
	mrs	x1, sctlr_el1
	str	x1, [x28, #(SL_SCTLR * 8)]
	ldr	x1, [x28, #(SL_READY * 8)]
	add	x1, x1, #1
	str	x1, [x28, #(SL_READY * 8)]
	ldr	x1, =0x1234000
	msr	vbar_el1, x1
	ldr	x20, =SMP_CTL
1:	ldr	x1, [x20, #(CTL_PHASE * 8)]
	cbz	x1, 1b
	ldr	w0, =PSCI_CPU_OFF_FN
	hvc	#0
	smp_fail 30, x0

	.ltorg
SMP_ROUTINES
