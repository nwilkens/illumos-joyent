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
#include <stdio.h>
#include <unistd.h>

#include <sys/types.h>
#include <sys/time.h>
#include <sys/vmm.h>
#include <vmmapi.h>

#include "in_guest.h"
#include "payload_smp.h"
#include "smp_common.h"

#define	NCPU		4
#define	NSGI		1000
#define	MAX_HOST_CPUS	256

/*
 * Two VMs whose vCPU threads are bound in pairs to the same host CPUs.  VM A
 * sends SGIs to all its vCPUs as fast as it can, with the affinities that
 * name vCPUs in VM B too.  VM B counts NSGI SGIs from vCPU 0 to vCPU 1 and
 * keeps its last vCPU off.  VM B must see exactly its own SGIs, and its last
 * vCPU must stay off.
 */
int
main(int argc __unused, char *argv[])
{
	const char *test_suite_name = basename(argv[0]);
	processorid_t all[MAX_HOST_CPUS], bind[NCPU];
	struct vmctx *ctxa, *ctxb;
	enum vcpu_run_state rs;
	smp_vm_t a, b;
	uint64_t agot = 0;
	hrtime_t t;
	uint_t n;

	test_timeout(180);
	n = smp_host_cpus(all, MAX_HOST_CPUS);
	if (n < NCPU)
		test_fail_msg("need %u host CPUs\n", NCPU);
	for (uint_t i = 0; i < NCPU; i++)
		bind[i] = all[i * n / NCPU];

	ctxa = test_initialize(test_suite_name);
	ctxb = test_create_vm("-b");
	smp_setup(&a, ctxa, NCPU, true);
	smp_setup(&b, ctxb, NCPU, true);
	a.sv_bind = bind;
	b.sv_bind = bind;
	a.sv_ctl[CTL_NCPU] = NCPU;
	a.sv_ctl[CTL_ROLE] = 0;
	b.sv_ctl[CTL_NCPU] = NCPU;
	b.sv_ctl[CTL_ROLE] = 1;
	smp_start(&a);
	smp_start(&b);

	t = gethrtime();
	while (b.sv_ctl[CTL_DONE] == 0 && b.sv_ctl[CTL_FAIL] == 0) {
		if (gethrtime() - t > SEC2NSEC(60))
			test_fail_msg("VM B did not finish\n");
		(void) usleep(10000);
	}
	if (vm_get_run_state(b.sv_vcpu[NCPU - 1], &rs) != 0)
		test_fail_errno(errno, "Could not read a run state");
	if (rs != VRS_HALT)
		test_fail_msg("VM B's vcpu %u is in state 0x%x\n", NCPU - 1,
		    rs);
	(void) sleep(1);
	a.sv_ctl[CTL_STOP] = 1;
	b.sv_ctl[CTL_STOP] = 1;
	smp_join(&a);
	smp_join(&b);
	smp_check_off(&a);
	smp_check_off(&b);

	for (uint_t i = 0; i < NCPU; i++) {
		volatile uint64_t *sa = smp_slot(&a, i);
		volatile uint64_t *sb = smp_slot(&b, i);

		agot += sa[SL_SGI + 1];
		for (uint_t s = 0; s < 8; s++) {
			const uint64_t want = (i == 1 && s == 2) ? NSGI : 0;

			if (sb[SL_SGI + s] != want) {
				test_fail_msg("VM B vcpu %u took SGI %u %lu "
				    "times\n", i, s, sb[SL_SGI + s]);
			}
		}
		if (sb[SL_OTHER] != 0 || sa[SL_OTHER] != 0)
			test_fail_msg("vcpu %u took other interrupts\n", i);
	}
	if (smp_slot(&b, NCPU - 1)[SL_READY] != 0)
		test_fail_msg("VM B's last vCPU ran\n");
	if (agot == 0)
		test_fail_msg("VM A took no SGIs\n");
	(void) printf("host CPUs %d %d %d %d: VM A sent %lu SGIs and took %lu; "
	    "VM B took its %u\n", bind[0], bind[1], bind[2], bind[3],
	    smp_slot(&a, 0)[SL_SENT] + smp_slot(&a, 1)[SL_SENT] +
	    smp_slot(&a, 2)[SL_SENT] + smp_slot(&a, 3)[SL_SENT], agot, NSGI);
	test_pass();
}
