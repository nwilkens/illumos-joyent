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

/* Read the guest's ID and cache registers into x0-x27 and exit. */
	.text
	.globl	start
start:
	mrs	x0, midr_el1
	mrs	x1, mpidr_el1
	mrs	x2, revidr_el1
	mrs	x3, id_aa64pfr0_el1
	mrs	x4, id_aa64pfr1_el1
	mrs	x5, s3_0_c0_c4_2		/* ID_AA64PFR2_EL1 */
	mrs	x6, s3_0_c0_c4_4		/* ID_AA64ZFR0_EL1 */
	mrs	x7, s3_0_c0_c4_5		/* ID_AA64SMFR0_EL1 */
	mrs	x8, id_aa64dfr0_el1
	mrs	x9, id_aa64dfr1_el1
	mrs	x10, id_aa64afr0_el1
	mrs	x11, id_aa64isar0_el1
	mrs	x12, id_aa64isar1_el1
	mrs	x13, s3_0_c0_c6_2		/* ID_AA64ISAR2_EL1 */
	mrs	x14, s3_0_c0_c6_3		/* ID_AA64ISAR3_EL1 */
	mrs	x15, id_aa64mmfr0_el1
	mrs	x16, id_aa64mmfr1_el1
	mrs	x17, s3_0_c0_c7_2		/* ID_AA64MMFR2_EL1 */
	mrs	x18, s3_0_c0_c7_3		/* ID_AA64MMFR3_EL1 */
	mrs	x19, s3_0_c0_c7_4		/* ID_AA64MMFR4_EL1 */
	mrs	x20, id_pfr0_el1
	mrs	x21, mvfr0_el1
	mrs	x22, ctr_el0
	mrs	x23, clidr_el1
	mrs	x24, aidr_el1
	msr	csselr_el1, xzr
	isb
	mrs	x25, ccsidr_el1
	mov	x26, #2
	msr	csselr_el1, x26
	isb
	mrs	x26, ccsidr_el1
	mrs	x27, dczid_el0
	hvc	#1
1:	b	1b
