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
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include <sys/types.h>
#include <sys/time.h>
#include <sys/vmm.h>
#include <vmmapi.h>

#include "in_guest.h"
#include "payload_smp.h"
#include "smp_common.h"

/* The worst a 1 ms sleep of a host thread may overshoot, in ms */
#define	MAX_LATENCY_MS	250

/*
 * Every vCPU sends SGIs to all the others as fast as it can.  Each must make
 * progress, and a host thread that sleeps 1 ms at a time must keep running.
 * argv[1] is the number of vCPUs (default: one per host CPU), argv[2] the
 * seconds to run (default 10).
 */
int
main(int argc, char *argv[])
{
	const char *test_suite_name = basename(argv[0]);
	const struct timespec ms = { 0, 1000000 };
	struct vmctx *ctx;
	smp_vm_t sv;
	uint_t ncpu, secs;
	uint64_t sent = 0, got = 0, minsent = UINT64_MAX, n = 0;
	hrtime_t end, worst = 0, sum = 0;

	ncpu = (argc > 1) ? (uint_t)strtoul(argv[1], NULL, 0) :
	    (uint_t)sysconf(_SC_NPROCESSORS_ONLN);
	secs = (argc > 2) ? (uint_t)strtoul(argv[2], NULL, 0) : 10;
	if (ncpu < 2 || ncpu > VM_MAXCPU || secs == 0)
		test_fail_msg("usage: %s [ncpu [seconds]]\n", argv[0]);
	test_timeout(secs + 120);

	ctx = test_initialize(test_suite_name);
	smp_setup(&sv, ctx, ncpu, true);
	sv.sv_ctl[CTL_NCPU] = ncpu;
	sv.sv_ctl[CTL_ROLE] = 0;
	smp_start(&sv);

	end = gethrtime() + SEC2NSEC(secs);
	while (gethrtime() < end) {
		const hrtime_t t = gethrtime();
		hrtime_t late;

		(void) nanosleep(&ms, NULL);
		late = gethrtime() - t - MSEC2NSEC(1);
		if (late > worst)
			worst = late;
		sum += late;
		n++;
	}
	sv.sv_ctl[CTL_STOP] = 1;
	smp_join(&sv);
	smp_check_off(&sv);

	for (uint_t i = 0; i < ncpu; i++) {
		volatile uint64_t *sl = smp_slot(&sv, i);

		sent += sl[SL_SENT];
		got += sl[SL_SGI + 1];
		if (sl[SL_SENT] < minsent)
			minsent = sl[SL_SENT];
		if (sl[SL_SENT] == 0 || sl[SL_SGI + 1] == 0) {
			test_fail_msg("vcpu %u sent %lu and took %lu SGIs\n",
			    i, sl[SL_SENT], sl[SL_SGI + 1]);
		}
		if (sl[SL_OTHER] != 0)
			test_fail_msg("vcpu %u took other interrupts\n", i);
	}
	(void) printf("%u vCPUs, %u s: %lu SGI writes (fewest from one vCPU "
	    "%lu), %lu taken\n", ncpu, secs, sent, minsent, got);
	(void) printf("host 1 ms sleep overshoot: mean %lld us, worst %lld "
	    "us over %lu sleeps\n", sum / (hrtime_t)n / 1000, worst / 1000, n);
	if (worst > MSEC2NSEC(MAX_LATENCY_MS))
		test_fail_msg("host thread starved\n");
	test_pass();
}
