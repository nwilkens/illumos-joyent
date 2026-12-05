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

#ifndef	_ASM_HYPREGS_H
#define	_ASM_HYPREGS_H

/*
 * Accessors for the system registers used by a hypervisor that runs with
 * HCR_EL2.E2H set. They may only be used at EL2.
 */

#include <sys/types.h>
#include <sys/debug.h>

#ifdef	__cplusplus
extern "C" {
#endif

#define	ICH_LR_MAX	16
#define	ICH_APR_MAX	4

/*
 * EL2 registers.
 */
static __inline__ uint64_t
read_hcr_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, hcr_el2":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_hcr_el2(uint64_t reg)
{
	__asm__ __volatile__("msr hcr_el2, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_vtcr_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, vtcr_el2":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_vtcr_el2(uint64_t reg)
{
	__asm__ __volatile__("msr vtcr_el2, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_vttbr_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, vttbr_el2":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_vttbr_el2(uint64_t reg)
{
	__asm__ __volatile__("msr vttbr_el2, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_vpidr_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, vpidr_el2":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_vpidr_el2(uint64_t reg)
{
	__asm__ __volatile__("msr vpidr_el2, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_vmpidr_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, vmpidr_el2":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_vmpidr_el2(uint64_t reg)
{
	__asm__ __volatile__("msr vmpidr_el2, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_cptr_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, cptr_el2":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_cptr_el2(uint64_t reg)
{
	__asm__ __volatile__("msr cptr_el2, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_mdcr_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, mdcr_el2":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_mdcr_el2(uint64_t reg)
{
	__asm__ __volatile__("msr mdcr_el2, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_tpidr_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, tpidr_el2":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_tpidr_el2(uint64_t reg)
{
	__asm__ __volatile__("msr tpidr_el2, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_cnthctl_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, cnthctl_el2":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_cnthctl_el2(uint64_t reg)
{
	__asm__ __volatile__("msr cnthctl_el2, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_cntvoff_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, cntvoff_el2":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_cntvoff_el2(uint64_t reg)
{
	__asm__ __volatile__("msr cntvoff_el2, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_icc_sre_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, icc_sre_el2":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_icc_sre_el2(uint64_t reg)
{
	__asm__ __volatile__("msr icc_sre_el2, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_esr_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, esr_el2":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_esr_el2(uint64_t reg)
{
	__asm__ __volatile__("msr esr_el2, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_far_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, far_el2":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_far_el2(uint64_t reg)
{
	__asm__ __volatile__("msr far_el2, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_hpfar_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, hpfar_el2":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_hpfar_el2(uint64_t reg)
{
	__asm__ __volatile__("msr hpfar_el2, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_elr_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, elr_el2":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_elr_el2(uint64_t reg)
{
	__asm__ __volatile__("msr elr_el2, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_spsr_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, spsr_el2":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_spsr_el2(uint64_t reg)
{
	__asm__ __volatile__("msr spsr_el2, %0"::"r"(reg):"memory");
}

/*
 * The assembler does not know all of the following names, so they are
 * written as encodings.
 */
static __inline__ uint64_t
read_hcrx_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_4_c1_c2_2":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_hcrx_el2(uint64_t reg)
{
	__asm__ __volatile__("msr s3_4_c1_c2_2, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_hfgrtr_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_4_c1_c1_4":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_hfgrtr_el2(uint64_t reg)
{
	__asm__ __volatile__("msr s3_4_c1_c1_4, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_hfgwtr_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_4_c1_c1_5":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_hfgwtr_el2(uint64_t reg)
{
	__asm__ __volatile__("msr s3_4_c1_c1_5, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_hfgitr_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_4_c1_c1_6":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_hfgitr_el2(uint64_t reg)
{
	__asm__ __volatile__("msr s3_4_c1_c1_6, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_hdfgrtr_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_4_c3_c1_4":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_hdfgrtr_el2(uint64_t reg)
{
	__asm__ __volatile__("msr s3_4_c3_c1_4, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_hdfgwtr_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_4_c3_c1_5":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_hdfgwtr_el2(uint64_t reg)
{
	__asm__ __volatile__("msr s3_4_c3_c1_5, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_hafgrtr_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_4_c3_c1_6":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_hafgrtr_el2(uint64_t reg)
{
	__asm__ __volatile__("msr s3_4_c3_c1_6, %0"::"r"(reg):"memory");
}

/*
 * EL1 and EL0 registers reached from EL2 when HCR_EL2.E2H is set.
 */
static __inline__ uint64_t
read_sctlr_el12(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_5_c1_c0_0":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_sctlr_el12(uint64_t reg)
{
	__asm__ __volatile__("msr s3_5_c1_c0_0, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_cpacr_el12(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_5_c1_c0_2":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_cpacr_el12(uint64_t reg)
{
	__asm__ __volatile__("msr s3_5_c1_c0_2, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_ttbr0_el12(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_5_c2_c0_0":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_ttbr0_el12(uint64_t reg)
{
	__asm__ __volatile__("msr s3_5_c2_c0_0, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_ttbr1_el12(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_5_c2_c0_1":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_ttbr1_el12(uint64_t reg)
{
	__asm__ __volatile__("msr s3_5_c2_c0_1, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_tcr_el12(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_5_c2_c0_2":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_tcr_el12(uint64_t reg)
{
	__asm__ __volatile__("msr s3_5_c2_c0_2, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_spsr_el12(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_5_c4_c0_0":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_spsr_el12(uint64_t reg)
{
	__asm__ __volatile__("msr s3_5_c4_c0_0, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_elr_el12(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_5_c4_c0_1":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_elr_el12(uint64_t reg)
{
	__asm__ __volatile__("msr s3_5_c4_c0_1, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_afsr0_el12(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_5_c5_c1_0":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_afsr0_el12(uint64_t reg)
{
	__asm__ __volatile__("msr s3_5_c5_c1_0, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_afsr1_el12(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_5_c5_c1_1":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_afsr1_el12(uint64_t reg)
{
	__asm__ __volatile__("msr s3_5_c5_c1_1, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_esr_el12(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_5_c5_c2_0":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_esr_el12(uint64_t reg)
{
	__asm__ __volatile__("msr s3_5_c5_c2_0, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_far_el12(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_5_c6_c0_0":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_far_el12(uint64_t reg)
{
	__asm__ __volatile__("msr s3_5_c6_c0_0, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_mair_el12(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_5_c10_c2_0":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_mair_el12(uint64_t reg)
{
	__asm__ __volatile__("msr s3_5_c10_c2_0, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_amair_el12(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_5_c10_c3_0":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_amair_el12(uint64_t reg)
{
	__asm__ __volatile__("msr s3_5_c10_c3_0, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_vbar_el12(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_5_c12_c0_0":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_vbar_el12(uint64_t reg)
{
	__asm__ __volatile__("msr s3_5_c12_c0_0, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_contextidr_el12(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_5_c13_c0_1":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_contextidr_el12(uint64_t reg)
{
	__asm__ __volatile__("msr s3_5_c13_c0_1, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_cntkctl_el12(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_5_c14_c1_0":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_cntkctl_el12(uint64_t reg)
{
	__asm__ __volatile__("msr s3_5_c14_c1_0, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_cntp_ctl_el02(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_5_c14_c2_1":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_cntp_ctl_el02(uint64_t reg)
{
	__asm__ __volatile__("msr s3_5_c14_c2_1, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_cntp_cval_el02(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_5_c14_c2_2":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_cntp_cval_el02(uint64_t reg)
{
	__asm__ __volatile__("msr s3_5_c14_c2_2, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_cntv_ctl_el02(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_5_c14_c3_1":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_cntv_ctl_el02(uint64_t reg)
{
	__asm__ __volatile__("msr s3_5_c14_c3_1, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_cntv_cval_el02(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_5_c14_c3_2":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_cntv_cval_el02(uint64_t reg)
{
	__asm__ __volatile__("msr s3_5_c14_c3_2, %0"::"r"(reg):"memory");
}

/*
 * GICv3 virtual interface control registers. ICC_SRE_EL2.SRE must be set
 * before any ICH register is accessed.
 */
static __inline__ uint64_t
read_ich_hcr_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_4_c12_c11_0":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_ich_hcr_el2(uint64_t reg)
{
	__asm__ __volatile__("msr s3_4_c12_c11_0, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_ich_vtr_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_4_c12_c11_1":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ uint64_t
read_ich_misr_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_4_c12_c11_2":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ uint64_t
read_ich_eisr_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_4_c12_c11_3":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ uint64_t
read_ich_elrsr_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_4_c12_c11_5":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ uint64_t
read_ich_vmcr_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_4_c12_c11_7":"=r"(reg)::"memory");
	return (reg);
}

static __inline__ void
write_ich_vmcr_el2(uint64_t reg)
{
	__asm__ __volatile__("msr s3_4_c12_c11_7, %0"::"r"(reg):"memory");
}

static __inline__ uint64_t
read_ich_lr_el2(uint_t n)
{
	uint64_t reg = 0;

	VERIFY3U(n, <, ICH_LR_MAX);
	switch (n) {
	case 0:
		__asm__ __volatile__("mrs %0, s3_4_c12_c12_0"
		    : "=r"(reg) :: "memory");
		break;
	case 1:
		__asm__ __volatile__("mrs %0, s3_4_c12_c12_1"
		    : "=r"(reg) :: "memory");
		break;
	case 2:
		__asm__ __volatile__("mrs %0, s3_4_c12_c12_2"
		    : "=r"(reg) :: "memory");
		break;
	case 3:
		__asm__ __volatile__("mrs %0, s3_4_c12_c12_3"
		    : "=r"(reg) :: "memory");
		break;
	case 4:
		__asm__ __volatile__("mrs %0, s3_4_c12_c12_4"
		    : "=r"(reg) :: "memory");
		break;
	case 5:
		__asm__ __volatile__("mrs %0, s3_4_c12_c12_5"
		    : "=r"(reg) :: "memory");
		break;
	case 6:
		__asm__ __volatile__("mrs %0, s3_4_c12_c12_6"
		    : "=r"(reg) :: "memory");
		break;
	case 7:
		__asm__ __volatile__("mrs %0, s3_4_c12_c12_7"
		    : "=r"(reg) :: "memory");
		break;
	case 8:
		__asm__ __volatile__("mrs %0, s3_4_c12_c13_0"
		    : "=r"(reg) :: "memory");
		break;
	case 9:
		__asm__ __volatile__("mrs %0, s3_4_c12_c13_1"
		    : "=r"(reg) :: "memory");
		break;
	case 10:
		__asm__ __volatile__("mrs %0, s3_4_c12_c13_2"
		    : "=r"(reg) :: "memory");
		break;
	case 11:
		__asm__ __volatile__("mrs %0, s3_4_c12_c13_3"
		    : "=r"(reg) :: "memory");
		break;
	case 12:
		__asm__ __volatile__("mrs %0, s3_4_c12_c13_4"
		    : "=r"(reg) :: "memory");
		break;
	case 13:
		__asm__ __volatile__("mrs %0, s3_4_c12_c13_5"
		    : "=r"(reg) :: "memory");
		break;
	case 14:
		__asm__ __volatile__("mrs %0, s3_4_c12_c13_6"
		    : "=r"(reg) :: "memory");
		break;
	case 15:
		__asm__ __volatile__("mrs %0, s3_4_c12_c13_7"
		    : "=r"(reg) :: "memory");
		break;
	}
	return (reg);
}

static __inline__ void
write_ich_lr_el2(uint_t n, uint64_t reg)
{
	VERIFY3U(n, <, ICH_LR_MAX);
	switch (n) {
	case 0:
		__asm__ __volatile__("msr s3_4_c12_c12_0, %0"
		    :: "r"(reg) : "memory");
		break;
	case 1:
		__asm__ __volatile__("msr s3_4_c12_c12_1, %0"
		    :: "r"(reg) : "memory");
		break;
	case 2:
		__asm__ __volatile__("msr s3_4_c12_c12_2, %0"
		    :: "r"(reg) : "memory");
		break;
	case 3:
		__asm__ __volatile__("msr s3_4_c12_c12_3, %0"
		    :: "r"(reg) : "memory");
		break;
	case 4:
		__asm__ __volatile__("msr s3_4_c12_c12_4, %0"
		    :: "r"(reg) : "memory");
		break;
	case 5:
		__asm__ __volatile__("msr s3_4_c12_c12_5, %0"
		    :: "r"(reg) : "memory");
		break;
	case 6:
		__asm__ __volatile__("msr s3_4_c12_c12_6, %0"
		    :: "r"(reg) : "memory");
		break;
	case 7:
		__asm__ __volatile__("msr s3_4_c12_c12_7, %0"
		    :: "r"(reg) : "memory");
		break;
	case 8:
		__asm__ __volatile__("msr s3_4_c12_c13_0, %0"
		    :: "r"(reg) : "memory");
		break;
	case 9:
		__asm__ __volatile__("msr s3_4_c12_c13_1, %0"
		    :: "r"(reg) : "memory");
		break;
	case 10:
		__asm__ __volatile__("msr s3_4_c12_c13_2, %0"
		    :: "r"(reg) : "memory");
		break;
	case 11:
		__asm__ __volatile__("msr s3_4_c12_c13_3, %0"
		    :: "r"(reg) : "memory");
		break;
	case 12:
		__asm__ __volatile__("msr s3_4_c12_c13_4, %0"
		    :: "r"(reg) : "memory");
		break;
	case 13:
		__asm__ __volatile__("msr s3_4_c12_c13_5, %0"
		    :: "r"(reg) : "memory");
		break;
	case 14:
		__asm__ __volatile__("msr s3_4_c12_c13_6, %0"
		    :: "r"(reg) : "memory");
		break;
	case 15:
		__asm__ __volatile__("msr s3_4_c12_c13_7, %0"
		    :: "r"(reg) : "memory");
		break;
	}
}

static __inline__ uint64_t
read_ich_ap0r_el2(uint_t n)
{
	uint64_t reg = 0;

	VERIFY3U(n, <, ICH_APR_MAX);
	switch (n) {
	case 0:
		__asm__ __volatile__("mrs %0, s3_4_c12_c8_0"
		    : "=r"(reg) :: "memory");
		break;
	case 1:
		__asm__ __volatile__("mrs %0, s3_4_c12_c8_1"
		    : "=r"(reg) :: "memory");
		break;
	case 2:
		__asm__ __volatile__("mrs %0, s3_4_c12_c8_2"
		    : "=r"(reg) :: "memory");
		break;
	case 3:
		__asm__ __volatile__("mrs %0, s3_4_c12_c8_3"
		    : "=r"(reg) :: "memory");
		break;
	}
	return (reg);
}

static __inline__ void
write_ich_ap0r_el2(uint_t n, uint64_t reg)
{
	VERIFY3U(n, <, ICH_APR_MAX);
	switch (n) {
	case 0:
		__asm__ __volatile__("msr s3_4_c12_c8_0, %0"
		    :: "r"(reg) : "memory");
		break;
	case 1:
		__asm__ __volatile__("msr s3_4_c12_c8_1, %0"
		    :: "r"(reg) : "memory");
		break;
	case 2:
		__asm__ __volatile__("msr s3_4_c12_c8_2, %0"
		    :: "r"(reg) : "memory");
		break;
	case 3:
		__asm__ __volatile__("msr s3_4_c12_c8_3, %0"
		    :: "r"(reg) : "memory");
		break;
	}
}

static __inline__ uint64_t
read_ich_ap1r_el2(uint_t n)
{
	uint64_t reg = 0;

	VERIFY3U(n, <, ICH_APR_MAX);
	switch (n) {
	case 0:
		__asm__ __volatile__("mrs %0, s3_4_c12_c9_0"
		    : "=r"(reg) :: "memory");
		break;
	case 1:
		__asm__ __volatile__("mrs %0, s3_4_c12_c9_1"
		    : "=r"(reg) :: "memory");
		break;
	case 2:
		__asm__ __volatile__("mrs %0, s3_4_c12_c9_2"
		    : "=r"(reg) :: "memory");
		break;
	case 3:
		__asm__ __volatile__("mrs %0, s3_4_c12_c9_3"
		    : "=r"(reg) :: "memory");
		break;
	}
	return (reg);
}

static __inline__ void
write_ich_ap1r_el2(uint_t n, uint64_t reg)
{
	VERIFY3U(n, <, ICH_APR_MAX);
	switch (n) {
	case 0:
		__asm__ __volatile__("msr s3_4_c12_c9_0, %0"
		    :: "r"(reg) : "memory");
		break;
	case 1:
		__asm__ __volatile__("msr s3_4_c12_c9_1, %0"
		    :: "r"(reg) : "memory");
		break;
	case 2:
		__asm__ __volatile__("msr s3_4_c12_c9_2, %0"
		    :: "r"(reg) : "memory");
		break;
	case 3:
		__asm__ __volatile__("msr s3_4_c12_c9_3, %0"
		    :: "r"(reg) : "memory");
		break;
	}
}

#ifdef	__cplusplus
}
#endif

#endif	/* _ASM_HYPREGS_H */
