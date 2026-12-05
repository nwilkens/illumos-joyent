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
 * Reset state of a vCPU and the EL2 trap configuration that confines it.
 *
 * The guest runs at EL1 with stage 2 enabled.  Everything it could use to
 * reach state outside the VM traps to EL2: SMC, implementation defined and ID
 * registers, set/way maintenance, the physical timer and counter, the PMU,
 * debug, trace, SPE, AMU, RAS error records, LORegions, SVE, SME, MTE and
 * pointer authentication keys.  MPAM is trapped by the world switch.
 * Interrupts and SErrors are routed to EL2.  With HCRX_EL2 and the
 * fine-grained trap registers zero, the features they enable stay disabled
 * and the registers they guard trap.
 */

#include <sys/types.h>
#include <sys/systm.h>
#include <sys/controlregs.h>
#include <sys/arm_features.h>
#include <asm/controlregs.h>
#include <asm/hypregs.h>

#include "vmm_hyp.h"

#define	MDCR_HPMN_MASK		0x1fUL
#define	MDCR_TPMCR		(1UL << 5)
#define	MDCR_TPM		(1UL << 6)
#define	MDCR_TDA		(1UL << 9)
#define	MDCR_TDOSA		(1UL << 10)
#define	MDCR_TDRA		(1UL << 11)
#define	MDCR_TPMS		(1UL << 14)
#define	MDCR_TTRF		(1UL << 19)
#define	MDCR_TDCC		(1UL << 27)

/* MIDR of the Arm Foundation model: a generic Armv8 implementation. */
#define	VMM_GUEST_MIDR		0x410fd0f0UL

#define	MPIDR_RES1		(1UL << 31)

/* OSLSR_EL1 at reset: the OS lock is implemented and locked. */
#define	OSLSR_RESET		0xa

#define	CNTHCTL_GUEST_CLEAR	(CNTHCTL_E2H_EL1PCTEN | CNTHCTL_E2H_EL1PTEN | \
	CNTHCTL_E2H_ECV | CNTHCTL_E2H_EL1TVT | CNTHCTL_E2H_EL1TVCT | \
	CNTHCTL_E2H_EL1NVPCT | CNTHCTL_E2H_EL1NVVCT | CNTHCTL_E2H_CNTVMASK | \
	CNTHCTL_E2H_CNTPMASK)

static uint64_t
vmm_guest_hcr(void)
{
	uint64_t hcr;

	hcr = HCR_RW | HCR_VM | HCR_SWIO | HCR_FMO | HCR_IMO | HCR_AMO |
	    HCR_FB | (0x1UL << 10) | HCR_TWI | HCR_TWE | HCR_TID1 | HCR_TID2 |
	    HCR_TID3 | HCR_TSC | HCR_TIDCP | HCR_TACR | HCR_TSW | HCR_E2H |
	    HCR_FWB;
	if (has_arm_feature(arm_features, ARM_FEAT_RAS))
		hcr |= HCR_TERR;
	if (has_arm_feature(arm_features, ARM_FEAT_LOR))
		hcr |= HCR_TLOR;
	return (hcr);
}

static uint64_t
vmm_guest_mdcr(void)
{
	uint64_t mdcr;

	mdcr = (read_mdcr_el2() & MDCR_HPMN_MASK) | MDCR_TPMCR | MDCR_TPM |
	    MDCR_TDA | MDCR_TDOSA | MDCR_TDRA;
	if (has_arm_feature(arm_features, ARM_FEAT_SPE))
		mdcr |= MDCR_TPMS;
	if (has_arm_feature(arm_features, ARM_FEAT_TRF))
		mdcr |= MDCR_TTRF;
	if (has_arm_feature(arm_features, ARM_FEAT_FGT))
		mdcr |= MDCR_TDCC;
	return (mdcr);
}

void
vmm_reset_vcpu(hypctx_t *hc, int vcpuid, uint64_t cntvoff)
{
	hyp_host_t *host = hc->hc_host;

	bzero(hc, sizeof (*hc));
	hc->hc_host = host;

	hc->hc_pstate = PSR_D | PSR_A | PSR_I | PSR_F | PSR_M_EL1h;
	hc->hc_sctlr_el1 = SCTLR_EL1_RES1;

	hc->hc_hcr = vmm_guest_hcr();
	hc->hc_mdcr = vmm_guest_mdcr();
	hc->hc_cptr = CPTR_EL2_FPEN | CPTR_EL2_TTA | CPTR_EL2_TAM;
	hc->hc_cnthctl = read_cnthctl_el2() & ~CNTHCTL_GUEST_CLEAR;
	hc->hc_oslsr_el1 = OSLSR_RESET;
	hc->hc_cntvoff = cntvoff;
	hc->hc_vpidr = VMM_GUEST_MIDR;
	hc->hc_vmpidr = MPIDR_RES1 | vmm_vcpu_affinity((uint_t)vcpuid);
}

/* The affinity fields of the MPIDR_EL1 of vCPU id (see VM_MAXCPU). */
uint64_t
vmm_vcpu_affinity(uint_t id)
{
	return (((uint64_t)(id / VMM_AFF0_CPUS) << 8) | (id % VMM_AFF0_CPUS));
}

/*
 * The vCPU below ncpus whose MPIDR_EL1 has the affinity aff, in the MPIDR
 * layout with nothing else set, or -1.
 */
int
vmm_affinity_vcpu(uint64_t aff, uint_t ncpus)
{
	const uint64_t aff0 = aff & 0xff;
	const uint64_t aff1 = (aff >> 8) & 0xff;
	uint64_t id;

	if ((aff & ~0xffffUL) != 0 || aff0 >= VMM_AFF0_CPUS)
		return (-1);
	id = aff1 * VMM_AFF0_CPUS + aff0;
	return (id < ncpus ? (int)id : -1);
}
