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
#include <sys/cpuvar.h>
#include <sys/controlregs.h>
#include <sys/hypregs.h>
#include <sys/hyp_caps.h>

extern cpuset_t cpu_ready_set;

static boolean_t hyp_vhe_all;

/*
 * Must run on the CPU being recorded, before it is added to cpu_ready_set.
 */
void
hyp_cpu_init(cpu_t *cp)
{
	struct machcpu *mcpu = &cp->cpu_m;

	ASSERT3P(cp, ==, CPU);

	mcpu->mcpu_boot_el = CURRENTEL_EL(read_CurrentEL());
	mcpu->mcpu_e2h = B_FALSE;
	if (mcpu->mcpu_boot_el == CURRENTEL_EL2 &&
	    (read_hcr_el2() & HCR_E2H) != 0) {
		mcpu->mcpu_e2h = B_TRUE;
	}
}

/*
 * Called once, after start_other_cpus() has brought up every CPU.
 */
void
hyp_caps_init(void)
{
	uint_t ncpu = 0;
	uint_t nvhe = 0;

	mutex_enter(&cpu_lock);
	for (processorid_t id = 0; id < NCPU; id++) {
		const cpu_t *cp = cpu[id];

		if (cp == NULL || !CPU_IN_SET(cpu_ready_set, id))
			continue;

		ncpu++;
		if (cp->cpu_m.mcpu_e2h)
			nvhe++;
	}
	mutex_exit(&cpu_lock);

	hyp_vhe_all = (ncpu != 0 && nvhe == ncpu) ? B_TRUE : B_FALSE;

	cmn_err(CE_CONT, "?hyp: EL2+E2H on %u of %u cpus\n", nvhe, ncpu);
}

boolean_t
hyp_vhe_all_cpus(void)
{
	return (hyp_vhe_all);
}
