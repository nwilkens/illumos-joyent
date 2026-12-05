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
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <unistd.h>

#include <sys/types.h>
#include <sys/time.h>
#include <sys/vmm.h>
#include <sys/vmm_dev.h>
#include <vmmapi.h>

#include "in_guest.h"

#define	SPIN_SECONDS	3

static struct vmctx *ctx;

static void *
suspender(void *arg __unused)
{
	(void) sleep(SPIN_SECONDS);
	if (vm_suspend(ctx, VM_SUSPEND_POWEROFF) != 0)
		test_fail_errno(errno, "Could not suspend VM");
	return (NULL);
}

/*
 * A guest spinning in "b ." stays in guest context across host clock ticks
 * until another thread suspends the VM.
 */
int
main(int argc, char *argv[])
{
	const char *test_suite_name = basename(argv[0]);
	struct vcpu *vcpu;
	struct vm_entry ventry = { 0 };
	struct vm_exit vexit = { 0 };
	pthread_t tid;
	hrtime_t start, elapsed;
	uint_t reentries = 0;
	uint64_t pc;
	int err;

	ctx = test_initialize(test_suite_name);
	if ((vcpu = vm_vcpu_open(ctx, 0)) == NULL)
		test_fail_errno(errno, "Could not open vcpu0");
	if ((err = test_setup_vcpu(vcpu, MEM_LOC_PAYLOAD)) != 0)
		test_fail_errno(err, "Could not initialize vcpu");
	if ((err = pthread_create(&tid, NULL, suspender, NULL)) != 0)
		test_fail_errno(err, "Could not create thread");

	start = gethrtime();
	while (test_run_vcpu(vcpu, &ventry, &vexit) == VEK_REENTR)
		reentries++;
	elapsed = gethrtime() - start;
	(void) pthread_join(tid, NULL);

	if (vexit.exitcode != VM_EXITCODE_SUSPENDED ||
	    vexit.u.suspended.how != VM_SUSPEND_POWEROFF)
		test_fail_vmexit(&vexit);
	pc = test_get_reg(vcpu, VM_REG_GUEST_PC);
	(void) printf("suspended how %d after %lld ms, %u reentries, pc %lx\n",
	    vexit.u.suspended.how, elapsed / 1000000, reentries, pc);
	if (elapsed < (hrtime_t)(SPIN_SECONDS - 1) * NANOSEC)
		test_fail_msg("guest left early\n");
	if (pc < MEM_LOC_PAYLOAD || pc >= MEM_LOC_PAYLOAD + 8)
		test_fail_msg("pc %lx is outside the spin loop\n", pc);
	test_pass();
}
