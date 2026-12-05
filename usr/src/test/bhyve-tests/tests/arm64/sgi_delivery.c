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

#include <libgen.h>
#include <stdio.h>

#include <sys/types.h>
#include <sys/vmm.h>
#include <vmmapi.h>

#include "in_guest.h"
#include "payload_smp.h"
#include "smp_common.h"

#define	NCPU	4

/* SGIs each vCPU must have taken, by INTID; see payload_sgi_delivery.S. */
static const uint64_t expected[NCPU][8] = {
	{ 0, 0, 0, 0, 0, 1, 0, 0 },
	{ 0, 0, 1, 1, 0, 1, 0, 1 },
	{ 0, 1, 0, 1, 0, 1, 0, 0 },
	{ 0, 0, 1, 1, 0, 0, 0, 0 },
};

/*
 * SGIs through ICC_SGI1R_EL1 to one vCPU, a target list, all but the sender
 * and affinities with no vCPU, and the pending and active state that other
 * vCPUs read of an SGI held in a list register.
 */
int
main(int argc __unused, char *argv[])
{
	const char *test_suite_name = basename(argv[0]);
	struct vmctx *ctx;
	smp_vm_t sv;

	test_timeout(120);
	ctx = test_initialize(test_suite_name);
	smp_setup(&sv, ctx, NCPU, true);
	smp_start(&sv);
	smp_join(&sv);
	smp_check_off(&sv);
	if (sv.sv_ctl[CTL_DONE] != 1)
		test_fail_msg("the guest did not finish\n");

	for (uint_t i = 0; i < NCPU; i++) {
		volatile uint64_t *sl = smp_slot(&sv, i);

		for (uint_t s = 0; s < 8; s++) {
			if (sl[SL_SGI + s] != expected[i][s]) {
				test_fail_msg("vcpu %u took SGI %u %lu times, "
				    "expected %lu\n", i, s, sl[SL_SGI + s],
				    expected[i][s]);
			}
		}
		if (sl[SL_OTHER] != 0)
			test_fail_msg("vcpu %u took %lu other interrupts\n", i,
			    sl[SL_OTHER]);
	}
	test_pass();
}
