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
#include <string.h>
#include <unistd.h>

#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#include <sys/vmm.h>
#include <sys/vmm_dev.h>
#include <vmmapi.h>

#include "in_guest.h"
#include "payload_smp.h"
#include "smp_common.h"

#define	NCPU		8
#define	MAX_DESTROY_MS	2000

/*
 * Destroy a VM while its eight vCPUs run, sleep, send SGIs, start and stop
 * each other, and read each other's interrupt state (payload_smp_teardown.S).
 * Each vCPU thread must come out of VM_RUN and the VM must go away.  argv[1]
 * is the number of rounds (default 20).
 */
int
main(int argc, char *argv[])
{
	const char *test_suite_name = basename(argv[0]);
	const uint_t rounds = (argc > 1) ? (uint_t)strtoul(argv[1], NULL, 0) :
	    20;
	hrtime_t worst = 0, sum = 0;

	test_timeout(60 + rounds * 10);
	(void) test_initialize(test_suite_name);
	srand48(getpid());

	for (uint_t r = 0; r < rounds; r++) {
		char suffix[16], name[VM_MAX_NAMELEN];
		struct vmctx *ctx;
		smp_vm_t sv;
		hrtime_t t;

		(void) snprintf(suffix, sizeof (suffix), "-%u", r);
		ctx = test_create_vm(suffix);
		(void) strlcpy(name, vm_get_name(ctx), sizeof (name));
		smp_setup(&sv, ctx, NCPU, true);
		sv.sv_quiet = true;
		smp_start(&sv);
		(void) usleep(50000 + (useconds_t)(lrand48() % 250000));

		t = gethrtime();
		if (ioctl(vm_get_device_fd(ctx), VM_DESTROY_SELF, 0) != 0)
			test_fail_errno(errno, "Could not destroy the VM");
		t = gethrtime() - t;
		smp_join(&sv);
		if (sv.sv_ctl[CTL_FAIL] != 0)
			test_fail_msg("guest failure %lu\n",
			    sv.sv_ctl[CTL_FAIL]);
		vm_close(ctx);
		test_forget_vm(ctx);

		if ((ctx = vm_open(name)) != NULL)
			test_fail_msg("VM %s still exists\n", name);
		if (t > worst)
			worst = t;
		sum += t;
	}
	(void) printf("%u rounds: destroy with %u vCPUs running took mean %lld "
	    "us, worst %lld us\n", rounds, NCPU, sum / rounds / 1000,
	    worst / 1000);
	if (worst > MSEC2NSEC(MAX_DESTROY_MS))
		test_fail_msg("destroy too slow\n");
	test_pass();
}
