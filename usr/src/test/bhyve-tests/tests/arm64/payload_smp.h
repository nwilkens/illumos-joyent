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

#ifndef _PAYLOAD_SMP_H_
#define	_PAYLOAD_SMP_H_

/*
 * Multi-vCPU payloads.  vCPU 0 starts at the payload's entry and starts the
 * others with PSCI CPU_ON.  The data page holds SMP_NCTL shared 64-bit
 * words, then one SMP_SLOT-byte slot per vCPU, which only that vCPU writes.
 * Memory is Device-nGnRnE with the MMU off, so no exclusives or atomics.
 */
#define	SMP_CTL			MEM_LOC_DATA
#define	SMP_NCTL		32
#define	SMP_SLOT_SHIFT		7
#define	SMP_SLOTS		(MEM_LOC_DATA + 0x100)

/* Shared words */
#define	CTL_STOP		0	/* set by the host */
#define	CTL_PHASE		1
#define	CTL_FAIL		2	/* nonzero: the guest saw an error */
#define	CTL_FAILVAL		3
#define	CTL_NCPU		4	/* set by the host */
#define	CTL_ROLE		5	/* set by the host */
#define	CTL_DONE		6

/* Slot words */
#define	SL_READY		0
#define	SL_CTXID		1
#define	SL_MPIDR		2
#define	SL_VBAR			3
#define	SL_SCTLR		4
#define	SL_SENT			5
#define	SL_OTHER		6	/* unexpected INTIDs */
#define	SL_ACK			7
#define	SL_SGI			8	/* 8 counters, for SGIs 0-7 */

#define	PSCI_VERSION_FN		0x84000000
#define	PSCI_CPU_OFF_FN		0x84000002
#define	PSCI_CPU_ON32_FN	0x84000003
#define	PSCI_AFF_INFO32_FN	0x84000004
#define	PSCI_SYSTEM_OFF_FN	0x84000008
#define	PSCI_FEATURES_FN	0x8400000a
#define	PSCI_CPU_ON_FN		0xc4000003
#define	PSCI_AFF_INFO_FN	0xc4000004

#ifdef _ASM

#define	SGI1R_IRM		(1 << 40)

/*
 * The helpers below use x12 and x13 for scratch, as the interrupt handler
 * uses x9-x11.
 */

/* \reg = \val, for values below 2^48 */
	.macro	ldimm reg, val
	movz	\reg, #((\val) & 0xffff)
	movk	\reg, #(((\val) >> 16) & 0xffff), lsl #16
	movk	\reg, #(((\val) >> 32) & 0xffff), lsl #32
	.endm

/* \dst = the number of this vCPU: Aff1 * 16 + Aff0. */
	.macro	smp_cpuid dst
	mrs	\dst, mpidr_el1
	ubfx	x12, \dst, #8, #8
	and	\dst, \dst, #0xff
	add	\dst, \dst, x12, lsl #4
	.endm

/* \dst = the MPIDR affinity of vCPU \id. */
	.macro	smp_aff dst, id
	lsr	x12, \id, #4
	and	\dst, \id, #0xf
	orr	\dst, \dst, x12, lsl #8
	.endm

/* \dst = CNTVCT_EL0 \secs seconds from now. */
	.macro	smp_deadline dst, secs
	mrs	\dst, cntfrq_el0
	mov	x12, #\secs
	mul	\dst, \dst, x12
	isb
	mrs	x12, cntvct_el0
	add	\dst, \dst, x12
	.endm

/* Branch to \label once CNTVCT_EL0 has reached \dl. */
	.macro	smp_expired dl, label
	isb
	mrs	x12, cntvct_el0
	cmp	x12, \dl
	b.hs	\label
	.endm

/* Spin for \ms milliseconds. */
	.macro	smp_delay_ms ms
	mrs	x13, cntfrq_el0
	mov	x12, #\ms
	mul	x13, x13, x12
	mov	x12, #1000
	udiv	x13, x13, x12
	isb
	mrs	x12, cntvct_el0
	add	x13, x13, x12
93:	isb
	mrs	x12, cntvct_el0
	cmp	x12, x13
	b.lo	93b
	.endm

/* \dst = the slot of vCPU \id. */
	.macro	smp_slot dst, id
	ldimm	\dst, SMP_SLOTS
	add	\dst, \dst, \id, lsl #SMP_SLOT_SHIFT
	.endm

/* Record a failure code and the value that caused it, then stop. */
	.macro	smp_fail code, val
	ldimm	x12, SMP_CTL
	str	\val, [x12, #(CTL_FAILVAL * 8)]
	mov	x13, #\code
	str	x13, [x12, #(CTL_FAIL * 8)]
	b	smp_system_off
	.endm

/* PSCI calls through HVC #0; the result is in x0. */
	.macro	psci_cpu_on target, entry, ctx
	ldimm	x0, PSCI_CPU_ON_FN
	mov	x1, \target
	mov	x2, \entry
	mov	x3, \ctx
	hvc	#0
	.endm

	.macro	psci_aff_info target, level
	ldimm	x0, PSCI_AFF_INFO_FN
	mov	x1, \target
	mov	x2, \level
	hvc	#0
	.endm

/* Fail with \code unless x0 is \val. */
	.macro	expect val, code
	mov	x14, #\val
	cmp	x0, x14
	b.eq	94f
	smp_fail \code, x0
94:
	.endm

/*
 * Like gic_init, for the vCPU numbered \id, with its own redistributor frame.
 * Clobbers x9 and x10.
 */
	.macro	gic_init_cpu id
	mov	x9, #GICD_BASE
	mov	w10, #0x2
	str	w10, [x9]
	mov	x9, #GICR_BASE
	add	x9, x9, \id, lsl #17
	str	wzr, [x9, #0x14]
92:	ldr	w10, [x9, #0x14]
	tbnz	w10, #2, 92b
	mov	x10, #7
	msr	ICC_SRE_EL1, x10
	isb
	mov	x10, #0xff
	msr	ICC_PMR_EL1, x10
	mov	x10, #1
	msr	ICC_IGRPEN1_EL1, x10
	isb
	.endm

/*
 * The common routines: smp_system_off ends the VM, and irq_entry counts the
 * interrupts of this vCPU in its slot, which x28 must hold.  Clobbers x9-x11
 * in the interrupted context.
 */
#define	SMP_ROUTINES					\
smp_system_off:						\
	ldimm	x0, PSCI_SYSTEM_OFF_FN;		\
	hvc	#0;					\
	b	.;					\
irq_entry:						\
	mrs	x9, ICC_IAR1_EL1;			\
	cmp	x9, #1023;				\
	b.eq	2f;					\
	cmp	x9, #8;					\
	b.hs	1f;					\
	add	x10, x28, #(SL_SGI * 8);		\
	ldr	x11, [x10, x9, lsl #3];			\
	add	x11, x11, #1;				\
	str	x11, [x10, x9, lsl #3];			\
	msr	ICC_EOIR1_EL1, x9;			\
	b	2f;					\
1:	ldr	x10, [x28, #(SL_OTHER * 8)];		\
	add	x10, x10, #1;				\
	str	x10, [x28, #(SL_OTHER * 8)];		\
	msr	ICC_EOIR1_EL1, x9;			\
2:	eret

#endif /* _ASM */

#endif /* _PAYLOAD_SMP_H_ */
