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

#ifndef _PAYLOAD_VGIC_H_
#define	_PAYLOAD_VGIC_H_

/*
 * The vGIC as test_attach_vgic() places it: the distributor and one
 * redistributor frame at the addresses of the QEMU virt machine's GIC.
 * test_attach_vgic_n() adds frames of GICR_SIZE after the first.
 */
#define	GICD_BASE		0x08000000
#define	GICD_SIZE		0x10000
#define	GICR_BASE		0x080a0000
#define	GICR_SIZE		0x20000
#define	GICR_SGI_BASE		(GICR_BASE + 0x10000)

#define	GICD_TYPER_VAL		0x249001f

#ifdef _ASM

#define	ICC_PMR_EL1		s3_0_c4_c6_0
#define	ICC_IAR0_EL1		s3_0_c12_c8_0
#define	ICC_DIR_EL1		s3_0_c12_c11_1
#define	ICC_RPR_EL1		s3_0_c12_c11_3
#define	ICC_SGI1R_EL1		s3_0_c12_c11_5
#define	ICC_ASGI1R_EL1		s3_0_c12_c11_6
#define	ICC_SGI0R_EL1		s3_0_c12_c11_7
#define	ICC_IAR1_EL1		s3_0_c12_c12_0
#define	ICC_EOIR1_EL1		s3_0_c12_c12_1
#define	ICC_HPPIR1_EL1		s3_0_c12_c12_2
#define	ICC_CTLR_EL1		s3_0_c12_c12_4
#define	ICC_SRE_EL1		s3_0_c12_c12_5
#define	ICC_IGRPEN1_EL1		s3_0_c12_c12_7
#define	ICC_SRE_EL2		s3_4_c12_c9_5
#define	ICH_HCR_EL2		s3_4_c12_c11_0
#define	ICH_VTR_EL2		s3_4_c12_c11_1
#define	ICC_IGRPEN1_EL3		s3_6_c12_c12_7

/*
 * Enable Group 1 in the distributor, wake the redistributor and enable the
 * CPU interface with every priority unmasked.  Clobbers x9 and x10.
 */
	.macro	gic_init
	mov	x9, #GICD_BASE
	mov	w10, #0x2
	str	w10, [x9]
	mov	x9, #GICR_BASE
	str	wzr, [x9, #0x14]
91:	ldr	w10, [x9, #0x14]
	tbnz	w10, #2, 91b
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
 * A vector table whose IRQ entries branch to the payload's irq_entry; the
 * synchronous ones are those of payload_vectors.h, which must be included
 * first.
 */
#define	GIC_VECTORS					\
	.balign	2048;					\
gic_vectors:						\
	VEC_SYNC(VEC_HVC_CUR_SP0);			\
	.balign	0x80;	b	irq_entry;		\
	.balign	0x80;	VEC_OTHER;			\
	.balign	0x80;	VEC_OTHER;			\
	.balign	0x80;	VEC_SYNC(VEC_HVC_CUR_SPX);	\
	.balign	0x80;	b	irq_entry;		\
	.balign	0x80;	VEC_OTHER;			\
	.balign	0x80;	VEC_OTHER;			\
	.balign	0x80;	VEC_SYNC(VEC_HVC_LOWER);	\
	.balign	0x80;	VEC_OTHER;			\
	.balign	0x80;	VEC_OTHER;			\
	.balign	0x80;	VEC_OTHER;			\
	.balign	0x80;	VEC_OTHER;			\
	.balign	0x80;	VEC_OTHER;			\
	.balign	0x80;	VEC_OTHER;			\
	.balign	0x80;	VEC_OTHER;			\
	.balign	0x80

#endif /* _ASM */

#endif /* _PAYLOAD_VGIC_H_ */
