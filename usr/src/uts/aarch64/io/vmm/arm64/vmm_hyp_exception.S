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
 * Guest entry and exit for the VHE world switch.
 *
 * vmm_do_call_guest() runs at EL2 with all of DAIF masked, after vmm_hyp_run()
 * has loaded the guest system registers and pointed VBAR_EL2 at
 * vmm_guest_vectors.  It saves the host callee-saved registers on the host
 * stack (SP_EL2), loads the guest general registers and ERETs.  An exception
 * from the guest enters a lower-EL slot of vmm_guest_vectors on the same
 * stack; the exit path saves the guest registers into the hypctx found
 * through TPIDR_EL2, restores the host TPIDR_EL1, scrubs the branch history
 * and returns to vmm_hyp_run() with the slot's HYP_EXIT_ value.
 *
 * Current-EL slots are only reached through a host bug, or through an AT
 * instruction in vmm_at_s1e1r() that faults.  The AT case resumes at a fixup
 * that returns PAR_EL1.F.  Anything else restores the host TPIDR_EL1, HCR_EL2
 * and VBAR_EL2 and enters the matching slot of the host vector table.
 */

#include <sys/asm_linkage.h>
#include "vmm_hyp.h"

#define	VEC_SLOT	128
#define	HOST_FRAME	96

	.data
	.balign	4
	.globl	vmm_bhb_mode
vmm_bhb_mode:
	.word	HYP_BHB_LOOP
	.globl	vmm_bhb_loop_k
vmm_bhb_loop_k:
	.word	132

	.text

/*
 * uint64_t vmm_do_call_guest(hypctx_t *hc)
 */
	ENTRY(vmm_do_call_guest)
	sub	sp, sp, #HOST_FRAME
	stp	x19, x20, [sp, #0]
	stp	x21, x22, [sp, #16]
	stp	x23, x24, [sp, #32]
	stp	x25, x26, [sp, #48]
	stp	x27, x28, [sp, #64]
	stp	x29, x30, [sp, #80]

	msr	tpidr_el2, x0
	ldr	x1, [x0, #HC_PC]
	msr	elr_el2, x1
	ldr	x1, [x0, #HC_PSTATE]
	msr	spsr_el2, x1
	ldr	x1, [x0, #HC_TPIDR_EL1]
	msr	tpidr_el1, x1

	ldp	x2, x3, [x0, #(2 * 8)]
	ldp	x4, x5, [x0, #(4 * 8)]
	ldp	x6, x7, [x0, #(6 * 8)]
	ldp	x8, x9, [x0, #(8 * 8)]
	ldp	x10, x11, [x0, #(10 * 8)]
	ldp	x12, x13, [x0, #(12 * 8)]
	ldp	x14, x15, [x0, #(14 * 8)]
	ldp	x16, x17, [x0, #(16 * 8)]
	ldp	x18, x19, [x0, #(18 * 8)]
	ldp	x20, x21, [x0, #(20 * 8)]
	ldp	x22, x23, [x0, #(22 * 8)]
	ldp	x24, x25, [x0, #(24 * 8)]
	ldp	x26, x27, [x0, #(26 * 8)]
	ldp	x28, x29, [x0, #(28 * 8)]
	ldr	x30, [x0, #(30 * 8)]
	ldp	x0, x1, [x0, #(0 * 8)]
	eret
	dsb	nsh
	isb
	SET_SIZE(vmm_do_call_guest)

/*
 * Common guest exit.  On entry x0 holds the HYP_EXIT_ value and the guest x0
 * and x1 are on the stack.
 */
	ENTRY_NP(vmm_guest_exit)
	mrs	x1, tpidr_el2
	stp	x2, x3, [x1, #(2 * 8)]
	stp	x4, x5, [x1, #(4 * 8)]
	stp	x6, x7, [x1, #(6 * 8)]
	stp	x8, x9, [x1, #(8 * 8)]
	stp	x10, x11, [x1, #(10 * 8)]
	stp	x12, x13, [x1, #(12 * 8)]
	stp	x14, x15, [x1, #(14 * 8)]
	stp	x16, x17, [x1, #(16 * 8)]
	stp	x18, x19, [x1, #(18 * 8)]
	stp	x20, x21, [x1, #(20 * 8)]
	stp	x22, x23, [x1, #(22 * 8)]
	stp	x24, x25, [x1, #(24 * 8)]
	stp	x26, x27, [x1, #(26 * 8)]
	stp	x28, x29, [x1, #(28 * 8)]
	str	x30, [x1, #(30 * 8)]
	ldp	x2, x3, [sp], #16
	stp	x2, x3, [x1, #(0 * 8)]
	str	x0, [x1, #HC_EXIT]

	mrs	x2, elr_el2
	str	x2, [x1, #HC_PC]
	mrs	x2, spsr_el2
	str	x2, [x1, #HC_PSTATE]
	mrs	x2, esr_el2
	str	x2, [x1, #HC_ESR]
	mrs	x2, far_el2
	str	x2, [x1, #HC_FAR]
	mrs	x2, hpfar_el2
	str	x2, [x1, #HC_HPFAR]

	/* Nothing may use curthread until the host TPIDR_EL1 is back. */
	mrs	x2, tpidr_el1
	str	x2, [x1, #HC_TPIDR_EL1]
	ldr	x3, [x1, #HC_HOST]
	ldr	x2, [x3, #HH_TPIDR_EL1]
	msr	tpidr_el1, x2

	/*
	 * Scrub guest-trained branch history before the next indirect branch.
	 * Module data can be out of adrp range, hence the literal loads.
	 */
	ldr	x2, =vmm_bhb_mode
	ldr	w2, [x2]
	cmp	w2, #HYP_BHB_CLRBHB
	b.eq	2f
	cmp	w2, #HYP_BHB_LOOP
	b.ne	4f
	ldr	x2, =vmm_bhb_loop_k
	ldr	w2, [x2]
	cbz	w2, 4f
1:	b	3f
3:	subs	w2, w2, #1
	b.ne	1b
	dsb	nsh
	isb
	b	4f
2:	hint	#22
	isb
4:
	ldr	x0, [x1, #HC_EXIT]
	ldp	x19, x20, [sp, #0]
	ldp	x21, x22, [sp, #16]
	ldp	x23, x24, [sp, #32]
	ldp	x25, x26, [sp, #48]
	ldp	x27, x28, [sp, #64]
	ldp	x29, x30, [sp, #80]
	add	sp, sp, #HOST_FRAME
	ret
	.ltorg
	SET_SIZE(vmm_guest_exit)

/*
 * uint64_t vmm_at_s1e1r(uint64_t va)
 *
 * Stage-1 translation of a guest VA with the guest context loaded.  Returns
 * PAR_EL1, or PAR_EL1.F alone if the AT instruction took an exception.
 */
	ENTRY(vmm_at_s1e1r)
	.globl	vmm_at_insn
vmm_at_insn:
	at	s1e1r, x0
	isb
	mrs	x0, par_el1
	ret
	.globl	vmm_at_fault
vmm_at_fault:
	mov	x0, #1
	ret
	SET_SIZE(vmm_at_s1e1r)

/*
 * Leave the world switch for the host vector at the same offset.  x0 and x1
 * are restored; x16 is lost, which only matters to the panic message.
 */
#define	HOST_VECTOR(off)				\
	.balign	VEC_SLOT;				\
	stp	x0, x1, [sp, #-16]!;			\
	mrs	x0, tpidr_el2;				\
	ldr	x0, [x0, #HC_HOST];			\
	ldr	x1, [x0, #HH_TPIDR_EL1];		\
	msr	tpidr_el1, x1;				\
	ldr	x1, [x0, #HH_HCR];			\
	msr	hcr_el2, x1;				\
	ldr	x1, [x0, #HH_VBAR];			\
	msr	vbar_el2, x1;				\
	isb;						\
	add	x16, x1, #(off);			\
	ldp	x0, x1, [sp], #16;			\
	br	x16

#define	GUEST_VECTOR(type)				\
	.balign	VEC_SLOT;				\
	stp	x0, x1, [sp, #-16]!;			\
	mov	x0, #(type);				\
	b	vmm_guest_exit

	.balign	2048
	ENTRY_NP(vmm_guest_vectors)
	/* Current EL with SP_EL0 */
	HOST_VECTOR(0x000)
	HOST_VECTOR(0x080)
	HOST_VECTOR(0x100)
	HOST_VECTOR(0x180)

	/* Current EL with SP_ELx; the sync slot handles the AT fixup */
	.balign	VEC_SLOT
	stp	x0, x1, [sp, #-16]!
	mrs	x0, elr_el2
	adr	x1, vmm_at_insn
	cmp	x0, x1
	b.ne	1f
	adr	x0, vmm_at_fault
	msr	elr_el2, x0
	ldp	x0, x1, [sp], #16
	eret
1:	ldp	x0, x1, [sp], #16
	b	vmm_host_sync
	HOST_VECTOR(0x280)
	HOST_VECTOR(0x300)
	HOST_VECTOR(0x380)

	/* Lower EL using AArch64 */
	GUEST_VECTOR(HYP_EXIT_SYNC)
	GUEST_VECTOR(HYP_EXIT_IRQ)
	GUEST_VECTOR(HYP_EXIT_FIQ)
	GUEST_VECTOR(HYP_EXIT_SERROR)

	/* Lower EL using AArch32 */
	GUEST_VECTOR(HYP_EXIT_SYNC32)
	GUEST_VECTOR(HYP_EXIT_IRQ)
	GUEST_VECTOR(HYP_EXIT_FIQ)
	GUEST_VECTOR(HYP_EXIT_SERROR)
	SET_SIZE(vmm_guest_vectors)

	ENTRY_NP(vmm_host_sync)
	HOST_VECTOR(0x200)
	SET_SIZE(vmm_host_sync)
