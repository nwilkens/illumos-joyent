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
 * VHE world switch.
 *
 * The host kernel runs at EL2 with HCR_EL2.{E2H,TGE} set, so the EL1 system
 * registers belong to the guest: the host reaches them through the _EL12 and
 * _EL02 names, and its own EL1 names redirect to EL2 registers.  A few
 * registers have no EL2 copy and are shared with the host: TPIDR_EL1 (the
 * host's curthread), TPIDR_EL0, TPIDRRO_EL0 and SP_EL0 (the host's user
 * thread), and PAR_EL1.  The guest values of TPIDR_EL1 are switched in
 * vmm_hyp_exception.S, so no C code runs with the guest's.
 *
 * vmm_hyp_run() is called with all of DAIF masked and returns with the host
 * state back in place.  The order is: save host controls, point VBAR_EL2 at
 * the guest vectors, load the guest EL1 state, load the EL2 controls with
 * HCR_EL2 last, invalidate the guest's stage-2 TLB entries if asked (this
 * needs TGE clear and the VMID loaded), enter, save the guest state, translate
 * the fault address if HPFAR_EL2 is not valid (this needs the guest stage-1
 * registers), restore the host controls and VBAR_EL2 last.
 */

#include <sys/types.h>
#include <sys/cpuid.h>
#include <sys/param.h>
#include <sys/sysmacros.h>
#include <sys/stddef.h>
#include <sys/debug.h>
#include <sys/errno.h>
#include <sys/kmem.h>
#include <sys/machparam.h>
#include <sys/controlregs.h>
#include <sys/arm_features.h>
#include <sys/hyp_caps.h>
#include <sys/hypregs.h>
#include <sys/trap.h>
#include <asm/controlregs.h>
#include <asm/hypregs.h>

#include "vmm_hyp.h"

CTASSERT(offsetof(hypctx_t, hc_x) == HC_X0);
CTASSERT(offsetof(hypctx_t, hc_pc) == HC_PC);
CTASSERT(offsetof(hypctx_t, hc_pstate) == HC_PSTATE);
CTASSERT(offsetof(hypctx_t, hc_esr) == HC_ESR);
CTASSERT(offsetof(hypctx_t, hc_far) == HC_FAR);
CTASSERT(offsetof(hypctx_t, hc_hpfar) == HC_HPFAR);
CTASSERT(offsetof(hypctx_t, hc_host) == HC_HOST);
CTASSERT(offsetof(hypctx_t, hc_exit) == HC_EXIT);
CTASSERT(offsetof(hypctx_t, hc_tpidr_el1) == HC_TPIDR_EL1);
CTASSERT(offsetof(hyp_host_t, hh_tpidr_el1) == HH_TPIDR_EL1);
CTASSERT(offsetof(hyp_host_t, hh_vbar) == HH_VBAR);
CTASSERT(offsetof(hyp_host_t, hh_hcr) == HH_HCR);

static hyp_host_t *hyp_hosts;
static uint64_t hyp_vtcr;
static bool hyp_has_hcx;
static bool hyp_has_fgt;
static bool hyp_has_ecv;
static uint_t hyp_ich_naprs;
static uint_t hyp_ich_nlrs;

#define	MPAM2_TRAPMPAM1EL1	(1UL << 48)
#define	MPAM2_TRAPMPAM0EL1	(1UL << 49)
#define	MPAM2_TIDR		(1UL << 58)
#define	MPAMHCR_TRAP_MPAMIDR	(1UL << 31)

static uint_t
hyp_parange(uint_t pa_bits)
{
	switch (pa_bits) {
	case 32:
		return (0);
	case 36:
		return (1);
	case 40:
		return (2);
	case 42:
		return (3);
	case 44:
		return (4);
	default:
		/* The 4K granule without LPA2 stops at 48 bits. */
		return (5);
	}
}

int
vmm_hyp_init(void)
{
	uint_t pre;

	hyp_has_hcx = has_arm_feature(arm_features, ARM_FEAT_HCX);
	hyp_has_fgt = has_arm_feature(arm_features, ARM_FEAT_FGT);
	hyp_has_ecv = has_arm_feature(arm_features, ARM_FEAT_ECV);

	hyp_ich_naprs = 0;
	hyp_ich_nlrs = 0;
	pre = hyp_ich_pre_bits();
	if (hyp_ich_lrs() != 0 && pre >= 5 && pre <= 7) {
		hyp_ich_naprs = 1U << (pre - 5);
		hyp_ich_nlrs = MIN(hyp_ich_lrs(), ICH_LR_MAX);
	}

	/* 39-bit IPA, level 1 start, 4K granule, inner shareable WBWA walks */
	hyp_vtcr = VTCR_EL2_RES1 | VTCR_EL2_PS(hyp_parange(hyp_pa_bits())) |
	    VTCR_EL2_TG0_4K | VTCR_EL2_SH0_ISH | VTCR_EL2_ORGN0_WBWA |
	    VTCR_EL2_IRGN0_WBWA | VTCR_EL2_SL0_4K_L1 |
	    VTCR_EL2_T0SZ(64 - 39);
	if (vmm_vmid_16bit())
		hyp_vtcr |= VTCR_EL2_VS;

	if (has_arm_feature(arm_features, ARM_FEAT_ECBHB)) {
		vmm_bhb_mode = HYP_BHB_NONE;
	} else if (has_arm_feature(arm_features, ARM_FEAT_CLRBHB)) {
		vmm_bhb_mode = HYP_BHB_CLRBHB;
	} else {
		vmm_bhb_mode = HYP_BHB_LOOP;
	}

	hyp_hosts = kmem_zalloc(NCPU * sizeof (hyp_host_t), KM_SLEEP);
	for (uint_t c = 0; c < NCPU; c++)
		hyp_hosts[c].hh_mpam = vmm_sysreg_cpu_mpam(c);
	return (0);
}

void
vmm_hyp_fini(void)
{
	kmem_free(hyp_hosts, NCPU * sizeof (hyp_host_t));
	hyp_hosts = NULL;
}

hyp_host_t *
vmm_hyp_host(processorid_t cpu)
{
	VERIFY3S(cpu, >=, 0);
	VERIFY3S(cpu, <, NCPU);
	return (&hyp_hosts[cpu]);
}

uint64_t
vmm_hyp_vtcr(void)
{
	return (hyp_vtcr);
}

static void
hyp_save_host(hyp_host_t *hh)
{
	hh->hh_tpidr_el1 = read_tpidr_el1();
	hh->hh_vbar = read_vbar();
	hh->hh_hcr = read_hcr_el2();
	hh->hh_cptr = read_cptr_el2();
	hh->hh_mdcr = read_mdcr_el2();
	hh->hh_cnthctl = read_cnthctl_el2();
	hh->hh_cntvoff = read_cntvoff_el2();
	if (hyp_has_hcx)
		hh->hh_hcrx = read_hcrx_el2();
	if (hyp_has_fgt) {
		hh->hh_hfgrtr = read_hfgrtr_el2();
		hh->hh_hfgwtr = read_hfgwtr_el2();
		hh->hh_hfgitr = read_hfgitr_el2();
		hh->hh_hdfgrtr = read_hdfgrtr_el2();
		hh->hh_hdfgwtr = read_hdfgwtr_el2();
	}
	hh->hh_sp_el0 = read_sp_el0();
	hh->hh_tpidr_el0 = read_tpidr_el0();
	hh->hh_tpidrro_el0 = read_tpidrro_el0();
	if (hyp_ich_naprs != 0)
		hh->hh_ich_vmcr = read_ich_vmcr_el2();
	if ((hh->hh_mpam & HYP_MPAM_PRESENT) != 0) {
		hh->hh_mpam2 = read_mpam2_el2();
		if ((hh->hh_mpam & HYP_MPAM_HCR) != 0)
			hh->hh_mpamhcr = read_mpamhcr_el2();
	}
}

static void
hyp_restore_host(const hyp_host_t *hh)
{
	write_hcr_el2(hh->hh_hcr);
	write_cptr_el2(hh->hh_cptr);
	write_mdcr_el2(hh->hh_mdcr);
	write_cnthctl_el2(hh->hh_cnthctl);
	write_cntvoff_el2(hh->hh_cntvoff);
	if (hyp_has_hcx)
		write_hcrx_el2(hh->hh_hcrx);
	if (hyp_has_fgt) {
		write_hfgrtr_el2(hh->hh_hfgrtr);
		write_hfgwtr_el2(hh->hh_hfgwtr);
		write_hfgitr_el2(hh->hh_hfgitr);
		write_hdfgrtr_el2(hh->hh_hdfgrtr);
		write_hdfgwtr_el2(hh->hh_hdfgwtr);
	}
	write_sp_el0(hh->hh_sp_el0);
	write_tpidr_el0(hh->hh_tpidr_el0);
	write_tpidrro_el0(hh->hh_tpidrro_el0);
	if (hyp_ich_naprs != 0)
		write_ich_vmcr_el2(hh->hh_ich_vmcr);
	if ((hh->hh_mpam & HYP_MPAM_PRESENT) != 0) {
		write_mpam2_el2(hh->hh_mpam2);
		if ((hh->hh_mpam & HYP_MPAM_HCR) != 0)
			write_mpamhcr_el2(hh->hh_mpamhcr);
	}
	isb();
}

/*
 * The guest may neither set nor read MPAM partition IDs: trap MPAM0_EL1,
 * MPAM1_EL1 (and MPAMSM_EL1, as EnMPAMSM stays clear) and MPAMIDR_EL1.  The
 * PARTID and PMG fields of MPAM2_EL2 stay the host's, for EL2 accesses
 * during the world switch.
 */
static void
hyp_load_guest_mpam(const hyp_host_t *hh)
{
	uint64_t mpam2;

	if ((hh->hh_mpam & HYP_MPAM_PRESENT) == 0)
		return;

	mpam2 = (hh->hh_mpam2 & ((1UL << 48) - 1)) | MPAM2_TRAPMPAM1EL1 |
	    MPAM2_TRAPMPAM0EL1;
	if ((hh->hh_mpam & HYP_MPAM_HCR) != 0)
		write_mpamhcr_el2(MPAMHCR_TRAP_MPAMIDR);
	else if ((hh->hh_mpam & HYP_MPAM_TIDR) != 0)
		mpam2 |= MPAM2_TIDR;
	write_mpam2_el2(mpam2);
}

/*
 * While the guest runs, the EL1 physical timer, which the guest cannot reach,
 * fires when the guest's emulated physical timer would, so the exit lets the
 * vGIC raise PPI 30.
 */
static void
hyp_arm_ptimer(hypctx_t *hc)
{
	const uint64_t ctl = hc->hc_cntp_ctl_el0;
	const uint64_t cval = hc->hc_cntp_cval_el0;
	uint64_t now, gnow, cv;

	hc->hc_cntp_armed = (ctl & (CNT_CTL_ENABLE | CNT_CTL_IMASK)) ==
	    CNT_CTL_ENABLE && (hc->hc_vt_lines & VT_LINE_PTIMER) == 0;
	if (!hc->hc_cntp_armed)
		return;

	now = read_cntpct();
	gnow = now - hc->hc_cntvoff;
	if (cval <= gnow)
		cv = now;
	else
		cv = now + MIN(cval - gnow, UINT64_MAX - now);
	write_cntp_cval_el02(cv);
	write_cntp_ctl_el02(CNT_CTL_ENABLE);
}

static void
hyp_load_guest(hypctx_t *hc)
{
	uint64_t ctl, cnthctl;

	write_sctlr_el12(hc->hc_sctlr_el1);
	write_cpacr_el12(hc->hc_cpacr_el1);
	write_ttbr0_el12(hc->hc_ttbr0_el1);
	write_ttbr1_el12(hc->hc_ttbr1_el1);
	write_tcr_el12(hc->hc_tcr_el1);
	write_mair_el12(hc->hc_mair_el1);
	write_amair_el12(hc->hc_amair_el1);
	write_vbar_el12(hc->hc_vbar_el1);
	write_esr_el12(hc->hc_esr_el1);
	write_far_el12(hc->hc_far_el1);
	write_afsr0_el12(hc->hc_afsr0_el1);
	write_afsr1_el12(hc->hc_afsr1_el1);
	write_contextidr_el12(hc->hc_contextidr_el1);
	write_cntkctl_el12(hc->hc_cntkctl_el1);
	write_elr_el12(hc->hc_elr_el1);
	write_spsr_el12(hc->hc_spsr_el1);
	write_sp_el0(hc->hc_sp_el0);
	write_sp_el1(hc->hc_sp_el1);
	write_tpidr_el0(hc->hc_tpidr_el0);
	write_tpidrro_el0(hc->hc_tpidrro_el0);
	write_par_el1(hc->hc_par_el1);

	for (uint_t i = 0; i < hyp_ich_naprs; i++) {
		write_ich_ap0r_el2(i, hc->hc_ich_ap0r[i]);
		write_ich_ap1r_el2(i, hc->hc_ich_ap1r[i]);
	}
	if (hyp_ich_naprs != 0)
		write_ich_vmcr_el2(hc->hc_ich_vmcr);
	if (hc->hc_ich_hcr != 0) {
		for (uint_t i = 0; i < hyp_ich_nlrs; i++) {
			write_ich_lr_el2(i,
			    i < hc->hc_ich_nlr ? hc->hc_ich_lr[i] : 0);
		}
		write_ich_hcr_el2(hc->hc_ich_hcr);
	}

	/*
	 * An expired, unmasked virtual timer would be taken by EL2 on every
	 * entry and the guest would never run.  Mask it in hardware while it
	 * is pending: with a vGIC, exactly when its line was sampled high for
	 * the list registers, so a timer that expires after the sample still
	 * causes an exit.  With FEAT_ECV the guest's timer accesses trap
	 * meanwhile, so it never sees the mask; without it, hyp_save_guest()
	 * removes the mask from the saved state.
	 */
	ctl = hc->hc_cntv_ctl_el0;
	cnthctl = hc->hc_cnthctl;
	if (hc->hc_vt_vgic) {
		hc->hc_cntv_hwmask = (hc->hc_vt_lines & VT_LINE_VTIMER) != 0;
		hyp_arm_ptimer(hc);
	} else {
		hc->hc_cntv_hwmask = (ctl & (CNT_CTL_ENABLE | CNT_CTL_IMASK)) ==
		    CNT_CTL_ENABLE &&
		    vmm_vtimer_count(hc) >= hc->hc_cntv_cval_el0;
	}
	if (hc->hc_cntv_hwmask) {
		ctl |= CNT_CTL_IMASK;
		if (hyp_has_ecv)
			cnthctl |= CNTHCTL_E2H_EL1TVT;
	}

	write_cptr_el2(hc->hc_cptr);
	write_mdcr_el2(hc->hc_mdcr);
	write_cnthctl_el2(cnthctl);
	write_cntvoff_el2(hc->hc_cntvoff);
	write_cntv_cval_el02(hc->hc_cntv_cval_el0);
	write_cntv_ctl_el02(ctl);
	write_vpidr_el2(hc->hc_vpidr);
	write_vmpidr_el2(hc->hc_vmpidr);
	hyp_load_guest_mpam(hc->hc_host);
	if (hyp_has_hcx)
		write_hcrx_el2(0);
	if (hyp_has_fgt) {
		write_hfgrtr_el2(0);
		write_hfgwtr_el2(0);
		write_hfgitr_el2(0);
		write_hdfgrtr_el2(0);
		write_hdfgwtr_el2(0);
	}
}

static void
hyp_save_guest(hypctx_t *hc)
{
	uint64_t ctl;

	hc->hc_sctlr_el1 = read_sctlr_el12();
	hc->hc_cpacr_el1 = read_cpacr_el12();
	hc->hc_ttbr0_el1 = read_ttbr0_el12();
	hc->hc_ttbr1_el1 = read_ttbr1_el12();
	hc->hc_tcr_el1 = read_tcr_el12();
	hc->hc_mair_el1 = read_mair_el12();
	hc->hc_amair_el1 = read_amair_el12();
	hc->hc_vbar_el1 = read_vbar_el12();
	hc->hc_esr_el1 = read_esr_el12();
	hc->hc_far_el1 = read_far_el12();
	hc->hc_afsr0_el1 = read_afsr0_el12();
	hc->hc_afsr1_el1 = read_afsr1_el12();
	hc->hc_contextidr_el1 = read_contextidr_el12();
	hc->hc_cntkctl_el1 = read_cntkctl_el12();
	hc->hc_elr_el1 = read_elr_el12();
	hc->hc_spsr_el1 = read_spsr_el12();
	hc->hc_sp_el0 = read_sp_el0();
	hc->hc_sp_el1 = read_sp_el1();
	hc->hc_tpidr_el0 = read_tpidr_el0();
	hc->hc_tpidrro_el0 = read_tpidrro_el0();
	hc->hc_par_el1 = read_par_el1();

	if (hyp_ich_naprs != 0)
		hc->hc_ich_vmcr = read_ich_vmcr_el2();
	for (uint_t i = 0; i < hyp_ich_naprs; i++) {
		hc->hc_ich_ap0r[i] = read_ich_ap0r_el2(i);
		hc->hc_ich_ap1r[i] = read_ich_ap1r_el2(i);
	}

	/* Nothing of the vGIC or the timers may interrupt the host. */
	hc->hc_ich_misr = 0;
	if (hc->hc_ich_hcr != 0) {
		hc->hc_ich_hcr = read_ich_hcr_el2();
		hc->hc_ich_misr = read_ich_misr_el2();
		write_ich_hcr_el2(0);
		for (uint_t i = 0; i < hc->hc_ich_nlr; i++) {
			hc->hc_ich_lr[i] = read_ich_lr_el2(i);
			write_ich_lr_el2(i, 0);
		}
	}
	if (hc->hc_cntp_armed) {
		write_cntp_ctl_el02(0);
		hc->hc_cntp_armed = false;
	}

	/* The guest timer must not fire into the host. */
	ctl = read_cntv_ctl_el02();
	write_cntv_ctl_el02(0);
	if (hc->hc_cntv_hwmask && hyp_has_ecv)
		return;
	if (hc->hc_cntv_hwmask && (ctl & CNT_CTL_ENABLE) != 0)
		ctl &= ~CNT_CTL_IMASK;
	hc->hc_cntv_ctl_el0 = ctl & (CNT_CTL_ENABLE | CNT_CTL_IMASK);
	hc->hc_cntv_cval_el0 = read_cntv_cval_el02();
}

/*
 * HPFAR_EL2 is only valid for stage-2 translation and access flag faults, and
 * for faults on a stage-1 table walk.  For a stage-2 permission fault, find
 * the IPA by repeating the guest's stage-1 translation.  Returns false if
 * that translation now fails, so the guest should simply retry the access.
 */
static bool
hyp_fixup_hpfar(hypctx_t *hc)
{
	uint64_t esr = hc->hc_esr;
	uint64_t iss = ESR_ISS(esr);
	uint64_t ec = ESR_EC(esr);
	uint64_t par;

	if (ec != T_DATA_ABORT && ec != T_INSTRUCTION_ABORT)
		return (true);
	if ((iss & ISS_XA_S1PTW) != 0 ||
	    ISS_XA_FSC_TYPE(iss) != FSC_TYPE_PERM)
		return (true);

	par = vmm_at_s1e1r(hc->hc_far);
	if ((par & PAR_F) != 0)
		return (false);
	hc->hc_hpfar = ((par & PAR_PA_MASK) >> 12) << 4;
	return (true);
}

/*
 * Enter the guest.  Returns the HYP_EXIT_ value, or HYP_EXIT_IRQ with the
 * guest state unchanged if the exit only needs a retry.
 */
uint64_t
vmm_hyp_run(hypctx_t *hc, uint64_t vttbr, bool flush)
{
	hyp_host_t *hh = hc->hc_host;
	uint64_t exit;

	ASSERT3U(read_daif() & (DAIF_DEBUG | DAIF_SERROR | DAIF_IRQ | DAIF_FIQ),
	    ==, DAIF_DEBUG | DAIF_SERROR | DAIF_IRQ | DAIF_FIQ);

	hyp_save_host(hh);
	write_tpidr_el2((uint64_t)hc);
	write_vbar((uint64_t)vmm_guest_vectors);
	isb();

	hyp_load_guest(hc);
	write_vtcr_el2(hyp_vtcr);
	write_vttbr_el2(vttbr);
	write_hcr_el2(hc->hc_hcr);
	isb();
	if (flush) {
		tlbi_vmalls12e1is();
		tlbi_sync_ish();
		isb();
		hc->hc_tlbi_ipa = 0;
	} else if (hc->hc_tlbi_ipa != 0) {
		/* An execute permission was just granted; see vmm_s2pt.c. */
		tlbi_ipas2e1(hc->hc_tlbi_ipa & ~HC_TLBI_VALID);
		dsb(nsh);
		tlbi_vmalle1();
		dsb(nsh);
		isb();
		hc->hc_tlbi_ipa = 0;
	}
	/* Publish stage-2 table updates to the walker. */
	dsb(ish);

	exit = vmm_do_call_guest(hc);

	hyp_save_guest(hc);
	if (exit == HYP_EXIT_SYNC && !hyp_fixup_hpfar(hc))
		exit = HYP_EXIT_IRQ;

	hyp_restore_host(hh);
	write_vbar(hh->hh_vbar);
	isb();

	return (exit);
}
