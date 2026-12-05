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
#include <stdlib.h>

#include <sys/types.h>
#include <sys/time.h>
#include <sys/vmm.h>
#include <sys/vmm_dev.h>
#include <vmmapi.h>

#include "in_guest.h"
#include "payload_smp.h"
#include "smp_common.h"

/*
 * PSCI CPU_ON of every vCPU the VM can have (or argv[1] of them), CPU_OFF of
 * each, a second CPU_ON from reset, and rejection of targets and entry points
 * that name nothing.  See payload_psci_cpu_on.S.
 */
int
main(int argc, char *argv[])
{
	const char *test_suite_name = basename(argv[0]);
	uint16_t sockets, cores, threads, maxcpus;
	struct vmctx *ctx;
	smp_vm_t sv;
	hrtime_t t0, t1;
	uint_t ncpu;

	test_timeout(600);
	ctx = test_initialize(test_suite_name);
	if (vm_get_topology(ctx, &sockets, &cores, &threads, &maxcpus) != 0)
		test_fail_errno(errno, "Could not read the topology");
	ncpu = (argc > 1) ? (uint_t)strtoul(argv[1], NULL, 0) : maxcpus;
	if (ncpu < 2 || ncpu > maxcpus)
		test_fail_msg("%u vCPUs: need 2 to %u\n", ncpu, maxcpus);

	smp_setup(&sv, ctx, ncpu, false);
	sv.sv_ctl[CTL_NCPU] = ncpu;
	t0 = gethrtime();
	smp_start(&sv);
	smp_join(&sv);
	t1 = gethrtime();
	smp_check_off(&sv);
	if (sv.sv_ctl[CTL_DONE] != 1)
		test_fail_msg("the guest did not finish\n");

	for (uint_t i = 1; i < ncpu; i++) {
		volatile uint64_t *sl = smp_slot(&sv, i);
		const uint64_t ready = (i == 1) ? 2 : 1;
		const uint64_t ctxid = (i == 1) ? 0xbeef : (0xc0de0000 | i);
		const uint64_t aff = ((uint64_t)(i / 16) << 8) | (i % 16);

		if (sl[SL_READY] != ready || sl[SL_CTXID] != ctxid) {
			test_fail_msg("vcpu %u: started %lu times, context "
			    "0x%lx\n", i, sl[SL_READY], sl[SL_CTXID]);
		}
		if ((sl[SL_MPIDR] & 0xff00ffffffUL) != aff)
			test_fail_msg("vcpu %u: MPIDR 0x%lx\n", i,
			    sl[SL_MPIDR]);
		if (sl[SL_VBAR] != 0 || (sl[SL_SCTLR] & 1) != 0) {
			test_fail_msg("vcpu %u: started with VBAR 0x%lx SCTLR "
			    "0x%lx\n", i, sl[SL_VBAR], sl[SL_SCTLR]);
		}
	}
	(void) printf("%u vCPUs started and stopped, vCPU 1 twice, in %lld "
	    "ms\n", ncpu, (t1 - t0) / 1000000);
	test_pass();
}
