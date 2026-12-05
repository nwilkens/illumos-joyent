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

#ifndef _PAYLOAD_VECTORS_H_
#define	_PAYLOAD_VECTORS_H_

/*
 * A guest EL1 vector table for payloads that take exceptions.  A synchronous
 * exception saves ESR_EL1, ELR_EL1, SPSR_EL1 and FAR_EL1 in x20-x23 and
 * exits with an HVC whose immediate names the vector; the host checks them
 * and re-enters.  The handler then resumes after the faulting instruction,
 * at x30 after an instruction abort, or at x28 in EL1 after an SVC from EL0.
 * Before each case the payload puts the case number in x18 and the address
 * of the instruction in x19.
 */
#define	VEC_HVC_CUR_SP0		2
#define	VEC_HVC_CUR_SPX		3
#define	VEC_HVC_LOWER		4
#define	VEC_HVC_OTHER		9

#define	VEC_OFF_CUR_SP0		0x000
#define	VEC_OFF_CUR_SPX		0x200
#define	VEC_OFF_LOWER		0x400
/* The HVC is the fifth instruction of a vector. */
#define	VEC_HVC_OFF		0x10

#ifdef _ASM

#define	VEC_SYNC(imm)		\
	mrs	x20, esr_el1;	\
	mrs	x21, elr_el1;	\
	mrs	x22, spsr_el1;	\
	mrs	x23, far_el1;	\
	hvc	imm;		\
	b	vec_resume

#define	VEC_OTHER		\
	hvc	#VEC_HVC_OTHER;	\
	b	.

	.text
	.balign	2048
vectors:
	VEC_SYNC(VEC_HVC_CUR_SP0)
	.balign	0x80
	VEC_OTHER
	.balign	0x80
	VEC_OTHER
	.balign	0x80
	VEC_OTHER
	.balign	0x80
	VEC_SYNC(VEC_HVC_CUR_SPX)
	.balign	0x80
	VEC_OTHER
	.balign	0x80
	VEC_OTHER
	.balign	0x80
	VEC_OTHER
	.balign	0x80
	VEC_SYNC(VEC_HVC_LOWER)
	.balign	0x80
	VEC_OTHER
	.balign	0x80
	VEC_OTHER
	.balign	0x80
	VEC_OTHER
	.balign	0x80
	VEC_OTHER
	.balign	0x80
	VEC_OTHER
	.balign	0x80
	VEC_OTHER
	.balign	0x80
	VEC_OTHER
	.balign	0x80

vec_resume:
	ubfx	x9, x20, #26, #6
	cmp	x9, #0x15
	b.eq	3f
	cmp	x9, #0x20
	b.eq	2f
	cmp	x9, #0x21
	b.eq	2f
	add	x21, x21, #4
	msr	elr_el1, x21
	eret
2:	msr	elr_el1, x30
	eret
3:	br	x28

#endif /* _ASM */

#endif /* _PAYLOAD_VECTORS_H_ */
