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
 * Four vCPUs.  vCPU 0 reads the pending and active bits of SGIs that vCPU 1
 * holds in list registers, then sends SGIs to one vCPU, to a list, to all but
 * itself, and to affinities that name no vCPU; vCPU 3 sends one to all but
 * itself.  Each vCPU counts the SGIs it takes in its slot.  The secondaries
 * act on CTL_PHASE and acknowledge each phase in SL_ACK:
 *
 *	1	vCPU 1 masks IRQs
 *	2	vCPU 1 unmasks IRQs
 *	3	vCPU 1 masks IRQs
 *	4	vCPU 1 acknowledges SGI 6, leaving it active
 *	5	vCPU 1 deactivates SGI 6 and unmasks IRQs
 *	6	vCPU 3 sends SGI 5 to all but itself
 */
#include "payload_common.h"
#include "payload_vgic.h"
#include "payload_smp.h"

#define	FRAME1_SGI	(GICR_BASE + 0x20000 + 0x10000)
#define	ISPENDR0	0x200
#define	ICPENDR0	0x280
#define	ISACTIVER0	0x300

/* x19 = vCPU number on entry. */
	.macro	sgi_cpu_init
	adr	x0, gic_vectors
	msr	vbar_el1, x0
	isb
	gic_init_cpu x19
	smp_slot x28, x19
	ldr	x20, =SMP_CTL
	msr	daifclr, #2
	.endm

/* Wait up to 10 s for the word at \base + \off to be \val. */
	.macro	wait_eq base, off, val, code
	smp_deadline x22, 10
95:	ldr	x0, [\base, #\off]
	cmp	x0, #\val
	b.eq	96f
	isb
	mrs	x12, cntvct_el0
	cmp	x12, x22
	b.lo	95b
	smp_fail \code, x0
96:
	.endm

	.macro	set_phase n
	mov	x0, #\n
	str	x0, [x20, #(CTL_PHASE * 8)]
	.endm

	.macro	sgi val
	ldr	x0, =\val
	msr	ICC_SGI1R_EL1, x0
	isb
	.endm

	.text
	.globl	start
start:
	mov	x19, #0
	sgi_cpu_init
	adr	x23, secondary
	mov	x21, #1
1:	smp_aff	x24, x21
	psci_cpu_on x24, x23, #0
	expect	0, 1
	add	x21, x21, #1
	cmp	x21, #4
	b.lo	1b

	mov	x21, #1
	smp_slot x24, x21
	mov	x21, #2
	smp_slot x25, x21
	mov	x21, #3
	smp_slot x26, x21
	wait_eq	x24, (SL_READY * 8), 1, 2
	wait_eq	x25, (SL_READY * 8), 1, 2
	wait_eq	x26, (SL_READY * 8), 1, 2
	ldr	x23, =FRAME1_SGI

	/* An SGI in vCPU 1's list registers reads as pending. */
	set_phase 1
	wait_eq	x24, (SL_ACK * 8), 1, 3
	sgi	((7 << 24) | (1 << 1))
	smp_delay_ms 5
	mov	x21, #100
2:	ldr	w0, [x23, #ISPENDR0]
	and	x0, x0, #(1 << 7)
	expect	(1 << 7), 40
	subs	x21, x21, #1
	b.ne	2b
	mov	w0, #(1 << 7)
	str	w0, [x23, #ICPENDR0]
	ldr	w0, [x23, #ISPENDR0]
	and	x0, x0, #(1 << 7)
	expect	0, 41

	/* Cleared, it is not taken; sent again, it is. */
	set_phase 2
	wait_eq	x24, (SL_ACK * 8), 2, 3
	smp_delay_ms 10
	ldr	x0, [x24, #((SL_SGI + 7) * 8)]
	expect	0, 42
	sgi	((7 << 24) | (1 << 1))
	wait_eq	x24, ((SL_SGI + 7) * 8), 1, 43

	/* An SGI that vCPU 1 has acknowledged reads as active. */
	set_phase 3
	wait_eq	x24, (SL_ACK * 8), 3, 3
	sgi	((6 << 24) | (1 << 1))
	set_phase 4
	wait_eq	x24, (SL_ACK * 8), 4, 3
	mov	x21, #100
3:	ldr	w0, [x23, #ISACTIVER0]
	and	x0, x0, #(1 << 6)
	expect	(1 << 6), 44
	subs	x21, x21, #1
	b.ne	3b
	ldr	w0, [x23, #ISPENDR0]
	and	x0, x0, #(1 << 6)
	expect	0, 45
	set_phase 5
	wait_eq	x24, (SL_ACK * 8), 5, 3
	smp_deadline x22, 10
4:	ldr	w0, [x23, #ISACTIVER0]
	tst	x0, #(1 << 6)
	b.eq	5f
	smp_expired x22, timeout46
	b	4b
5:
	/* One target, a list, and all but self */
	sgi	((1 << 24) | (1 << 2))
	wait_eq	x25, ((SL_SGI + 1) * 8), 1, 47
	sgi	((2 << 24) | (1 << 1) | (1 << 3))
	wait_eq	x24, ((SL_SGI + 2) * 8), 1, 48
	wait_eq	x26, ((SL_SGI + 2) * 8), 1, 48
	sgi	((3 << 24) | SGI1R_IRM)
	wait_eq	x24, ((SL_SGI + 3) * 8), 1, 49
	wait_eq	x25, ((SL_SGI + 3) * 8), 1, 49
	wait_eq	x26, ((SL_SGI + 3) * 8), 1, 49

	/* Aff1 1, RS 1, Aff2 1, Aff3 1: no such vCPUs */
	sgi	((4 << 24) | (1 << 16) | 0xffff)
	sgi	((4 << 24) | (1 << 44) | 0xf)
	sgi	((4 << 24) | (1 << 32) | 0xf)
	sgi	((4 << 24) | (1 << 48) | 0xf)
	smp_delay_ms 20

	/* From another vCPU */
	set_phase 6
	wait_eq	x26, (SL_ACK * 8), 6, 3
	wait_eq	x28, ((SL_SGI + 5) * 8), 1, 50
	wait_eq	x24, ((SL_SGI + 5) * 8), 1, 50
	wait_eq	x25, ((SL_SGI + 5) * 8), 1, 50
	smp_delay_ms 20
	mov	x0, #1
	str	x0, [x20, #(CTL_DONE * 8)]
	b	smp_system_off

timeout46:
	smp_fail 46, x0
timeout61:
	smp_fail 61, x0

secondary:
	smp_cpuid x19
	sgi_cpu_init
	mov	x0, #1
	str	x0, [x28, #(SL_READY * 8)]
	mov	x21, #0
loop:
	ldr	x1, [x20, #(CTL_PHASE * 8)]
	cmp	x1, x21
	b.eq	loop
	mov	x21, x1
	cmp	x19, #1
	b.ne	not1
	cmp	x21, #1
	b.ne	1f
	msr	daifset, #2
	b	ack
1:	cmp	x21, #2
	b.ne	2f
	msr	daifclr, #2
	b	ack
2:	cmp	x21, #3
	b.ne	3f
	msr	daifset, #2
	b	ack
3:	cmp	x21, #4
	b.ne	4f
	smp_deadline x22, 5
31:	mrs	x0, ICC_IAR1_EL1
	cmp	x0, #6
	b.eq	ack
	cmp	x0, #1023
	b.eq	32f
	smp_fail 60, x0
32:	smp_expired x22, timeout61
	b	31b
4:	cmp	x21, #5
	b.ne	ack
	mov	x0, #6
	msr	ICC_EOIR1_EL1, x0
	isb
	msr	daifclr, #2
	b	ack
not1:
	cmp	x19, #3
	b.ne	ack
	cmp	x21, #6
	b.ne	ack
	sgi	((5 << 24) | SGI1R_IRM)
ack:
	str	x21, [x28, #(SL_ACK * 8)]
	b	loop

	.ltorg
SMP_ROUTINES
#include "payload_vectors.h"
GIC_VECTORS
