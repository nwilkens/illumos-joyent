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

#include <errno.h>
#include <libgen.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include <sys/types.h>
#include <sys/sysmacros.h>
#include <sys/time.h>
#include <sys/vmm.h>
#include <vmmapi.h>

#include "in_guest.h"
#include "payload_smp.h"
#include "smp_common.h"

/*
 * The worst a 1 ms sleep of a host thread may overshoot, in ms, or twice what
 * the same number of spinning host threads cause, if that is more.
 */
#define	MAX_LATENCY_MS	250

typedef struct latency {
	hrtime_t	l_worst;
	hrtime_t	l_sum;
	uint64_t	l_n;
} latency_t;

static volatile bool spin_stop;

static void *
spin(void *arg __unused)
{
	while (!spin_stop)
		;
	return (NULL);
}

/* Sleep 1 ms at a time for secs seconds, and record by how much it is late. */
static void
sleep_latency(uint_t secs, latency_t *l)
{
	const struct timespec ms = { 0, 1000000 };
	const hrtime_t end = gethrtime() + SEC2NSEC(secs);

	bzero(l, sizeof (*l));
	while (gethrtime() < end) {
		const hrtime_t t = gethrtime();
		hrtime_t late;

		(void) nanosleep(&ms, NULL);
		late = gethrtime() - t - MSEC2NSEC(1);
		if (late > l->l_worst)
			l->l_worst = late;
		l->l_sum += late;
		l->l_n++;
	}
}

static void
print_latency(const char *what, const latency_t *l)
{
	(void) printf("host 1 ms sleep overshoot %s: mean %lld us, worst %lld "
	    "us over %lu sleeps\n", what, l->l_sum / (hrtime_t)l->l_n / 1000,
	    l->l_worst / 1000, l->l_n);
}

/*
 * Every vCPU sends SGIs to all the others as fast as it can.  Each must make
 * progress, and a host thread that sleeps 1 ms at a time must keep running.
 * How long it waits for a CPU depends on the scheduler, so the same number of
 * spinning host threads sets the bar first.  argv[1] is the number of vCPUs
 * (default: one per host CPU), argv[2] the seconds to run (default 10).
 */
int
main(int argc, char *argv[])
{
	const char *test_suite_name = basename(argv[0]);
	struct vmctx *ctx;
	smp_vm_t sv;
	uint_t ncpu, secs;
	uint64_t sent = 0, got = 0, minsent = UINT64_MAX;
	pthread_t *tids;
	latency_t base, storm;
	hrtime_t limit;

	ncpu = (argc > 1) ? (uint_t)strtoul(argv[1], NULL, 0) :
	    (uint_t)sysconf(_SC_NPROCESSORS_ONLN);
	secs = (argc > 2) ? (uint_t)strtoul(argv[2], NULL, 0) : 10;
	if (ncpu < 2 || ncpu > VM_MAXCPU || secs == 0)
		test_fail_msg("usage: %s [ncpu [seconds]]\n", argv[0]);
	test_timeout(2 * secs + 120);

	if ((tids = calloc(ncpu, sizeof (pthread_t))) == NULL)
		test_fail_errno(errno, "Could not allocate threads");
	for (uint_t i = 0; i < ncpu; i++) {
		if ((errno = pthread_create(&tids[i], NULL, spin, NULL)) != 0)
			test_fail_errno(errno, "Could not create a thread");
	}
	sleep_latency(secs, &base);
	spin_stop = true;
	for (uint_t i = 0; i < ncpu; i++)
		(void) pthread_join(tids[i], NULL);
	free(tids);

	ctx = test_initialize(test_suite_name);
	smp_setup(&sv, ctx, ncpu, true);
	sv.sv_ctl[CTL_NCPU] = ncpu;
	sv.sv_ctl[CTL_ROLE] = 0;
	smp_start(&sv);
	sleep_latency(secs, &storm);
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
	print_latency("with spinning threads", &base);
	print_latency("with the VM", &storm);
	limit = MAX(MSEC2NSEC(MAX_LATENCY_MS), 2 * base.l_worst);
	if (storm.l_worst > limit)
		test_fail_msg("host thread starved\n");
	test_pass();
}
