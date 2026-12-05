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
 * Records, for each CPU, the exception level the kernel runs at and the
 * properties a hypervisor depends on, and their intersection across all CPUs.
 */

#include <sys/types.h>
#include <sys/systm.h>
#include <sys/cmn_err.h>
#include <sys/debug.h>
#include <sys/sysmacros.h>
#include <sys/cpuvar.h>
#include <sys/cpuid.h>
#include <sys/controlregs.h>
#include <sys/hypregs.h>
#include <sys/gic_reg.h>
#include <sys/hyp_caps.h>

extern cpuset_t cpu_ready_set;

static boolean_t hyp_vhe_all;
static hyp_caps_t hyp_sys_caps;

static const uint32_t hyp_parange_bits[] = {
	[MMFR0_PARANGE_4G]	= 32,
	[MMFR0_PARANGE_64G]	= 36,
	[MMFR0_PARANGE_1T]	= 40,
	[MMFR0_PARANGE_4T]	= 42,
	[MMFR0_PARANGE_16T]	= 44,
	[MMFR0_PARANGE_256T]	= 48,
	[MMFR0_PARANGE_4P]	= 52,
	[MMFR0_PARANGE_64P]	= 56,
};

static uint32_t
hyp_decode_pa_bits(uint64_t mmfr0)
{
	uint_t pa = MMFR0_PARANGE(mmfr0);

	if (pa >= ARRAY_SIZE(hyp_parange_bits))
		return (0);
	return (hyp_parange_bits[pa]);
}

static uint32_t
hyp_decode_vmid_bits(uint64_t mmfr1)
{
	return (MMFR1_VMIDBITS(mmfr1) == MMFR1_FEAT_VMIDBITS_16 ? 16 : 8);
}

/*
 * The ICH registers exist only at EL2, and only when the GIC system register
 * interface is implemented and enabled for EL2.
 */
static void
hyp_read_ich_vtr(const struct machcpu *mcpu, hyp_caps_t *hc)
{
	uint64_t vtr;

	if (mcpu->mcpu_boot_el != CURRENTEL_EL2 ||
	    PFR0_GIC(read_id_aa64pfr0()) == 0 ||
	    (read_icc_sre_el2() & ICC_SRE_EL2_SRE) == 0) {
		return;
	}

	vtr = read_ich_vtr_el2();
	hc->hc_ich_vtr = (uint32_t)vtr;
	hc->hc_ich_lrs = ICH_VTR_NUM_LRS(vtr);
	hc->hc_ich_pri_bits = ICH_VTR_NUM_PRIBITS(vtr);
	hc->hc_ich_pre_bits = ICH_VTR_NUM_PREBITS(vtr);
	switch (ICH_VTR_IDBITS(vtr)) {
	case ICH_VTR_IDBITS_16:
		hc->hc_ich_id_bits = 16;
		break;
	case ICH_VTR_IDBITS_24:
		hc->hc_ich_id_bits = 24;
		break;
	default:
		hc->hc_ich_id_bits = 0;
		break;
	}
}

/*
 * Must run on the CPU being recorded, before it is added to cpu_ready_set.
 */
void
hyp_cpu_init(cpu_t *cp)
{
	struct machcpu *mcpu = &cp->cpu_m;
	hyp_caps_t *hc = &mcpu->mcpu_hyp;

	ASSERT3P(cp, ==, CPU);

	mcpu->mcpu_boot_el = CURRENTEL_EL(read_CurrentEL());
	mcpu->mcpu_e2h = B_FALSE;
	if (mcpu->mcpu_boot_el == CURRENTEL_EL2 &&
	    (read_hcr_el2() & HCR_E2H) != 0) {
		mcpu->mcpu_e2h = B_TRUE;
	}

	bzero(hc, sizeof (*hc));
	hc->hc_pa_bits = hyp_decode_pa_bits(read_id_aa64mmfr0());
	hc->hc_vmid_bits = hyp_decode_vmid_bits(read_id_aa64mmfr1());
	hyp_read_ich_vtr(mcpu, hc);
}

static boolean_t
hyp_caps_equal(const hyp_caps_t *a, const hyp_caps_t *b)
{
	return (a->hc_pa_bits == b->hc_pa_bits &&
	    a->hc_vmid_bits == b->hc_vmid_bits &&
	    a->hc_ich_vtr == b->hc_ich_vtr &&
	    a->hc_ich_lrs == b->hc_ich_lrs &&
	    a->hc_ich_pri_bits == b->hc_ich_pri_bits &&
	    a->hc_ich_pre_bits == b->hc_ich_pre_bits &&
	    a->hc_ich_id_bits == b->hc_ich_id_bits);
}

static void
hyp_caps_intersect(hyp_caps_t *sys, const hyp_caps_t *hc)
{
	sys->hc_pa_bits = MIN(sys->hc_pa_bits, hc->hc_pa_bits);
	sys->hc_vmid_bits = MIN(sys->hc_vmid_bits, hc->hc_vmid_bits);
	sys->hc_ich_vtr &= hc->hc_ich_vtr;
	sys->hc_ich_lrs = MIN(sys->hc_ich_lrs, hc->hc_ich_lrs);
	sys->hc_ich_pri_bits = MIN(sys->hc_ich_pri_bits, hc->hc_ich_pri_bits);
	sys->hc_ich_pre_bits = MIN(sys->hc_ich_pre_bits, hc->hc_ich_pre_bits);
	sys->hc_ich_id_bits = MIN(sys->hc_ich_id_bits, hc->hc_ich_id_bits);
}

/*
 * Called once, after start_other_cpus() has brought up every CPU.
 */
void
hyp_caps_init(void)
{
	const hyp_caps_t *first = NULL;
	hyp_caps_t sys;
	uint_t ncpu = 0;
	uint_t nvhe = 0;
	boolean_t uniform = B_TRUE;

	bzero(&sys, sizeof (sys));

	mutex_enter(&cpu_lock);
	for (processorid_t id = 0; id < NCPU; id++) {
		const cpu_t *cp = cpu[id];
		const hyp_caps_t *hc;

		if (cp == NULL || !CPU_IN_SET(cpu_ready_set, id))
			continue;

		ncpu++;
		if (cp->cpu_m.mcpu_e2h)
			nvhe++;

		hc = &cp->cpu_m.mcpu_hyp;
		if (first == NULL) {
			first = hc;
			sys = *hc;
			continue;
		}
		if (!hyp_caps_equal(first, hc))
			uniform = B_FALSE;
		hyp_caps_intersect(&sys, hc);
	}
	mutex_exit(&cpu_lock);

	hyp_vhe_all = (ncpu != 0 && nvhe == ncpu) ? B_TRUE : B_FALSE;
	if (!hyp_vhe_all) {
		sys.hc_ich_vtr = 0;
		sys.hc_ich_lrs = 0;
		sys.hc_ich_pri_bits = 0;
		sys.hc_ich_pre_bits = 0;
		sys.hc_ich_id_bits = 0;
	}
	/* Only the flag bits of a system-wide ICH_VTR_EL2 are meaningful. */
	sys.hc_ich_vtr &= ICH_VTR_FLAGS;
	hyp_sys_caps = sys;

	cmn_err(CE_CONT, "?hyp: EL2+E2H on %u of %u cpus, PA %u bits, "
	    "VMID %u bits, ICH LRs %u PRI %u PRE %u ID %u bits%s\n",
	    nvhe, ncpu, sys.hc_pa_bits, sys.hc_vmid_bits, sys.hc_ich_lrs,
	    sys.hc_ich_pri_bits, sys.hc_ich_pre_bits, sys.hc_ich_id_bits,
	    uniform ? "" : ", cpus differ");
}

boolean_t
hyp_vhe_all_cpus(void)
{
	return (hyp_vhe_all);
}

uint_t
hyp_pa_bits(void)
{
	return (hyp_sys_caps.hc_pa_bits);
}

uint_t
hyp_vmid_bits(void)
{
	return (hyp_sys_caps.hc_vmid_bits);
}

uint_t
hyp_ich_lrs(void)
{
	return (hyp_sys_caps.hc_ich_lrs);
}

uint_t
hyp_ich_pri_bits(void)
{
	return (hyp_sys_caps.hc_ich_pri_bits);
}

uint_t
hyp_ich_pre_bits(void)
{
	return (hyp_sys_caps.hc_ich_pre_bits);
}

uint_t
hyp_ich_id_bits(void)
{
	return (hyp_sys_caps.hc_ich_id_bits);
}

uint32_t
hyp_ich_vtr_flags(void)
{
	return (hyp_sys_caps.hc_ich_vtr);
}
