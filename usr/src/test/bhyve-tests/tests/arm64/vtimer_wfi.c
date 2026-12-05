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
#include <strings.h>
#include <unistd.h>

#include <sys/types.h>
#include <sys/time.h>
#include <sys/resource.h>
#include <sys/vmm.h>
#include <sys/vmm_dev.h>
#include <vmmapi.h>

#include "in_guest.h"

static void
expect_wfi_exit(struct vcpu *vcpu, struct vm_entry *ventry,
    struct vm_exit *vexit)
{
	while (test_run_vcpu(vcpu, ventry, vexit) == VEK_REENTR)
		;
	if (vexit->exitcode != VM_EXITCODE_WFI)
		test_fail_vmexit(vexit);
	(void) printf("WFI exit at pc %lx\n", vexit->pc);
}

static hrtime_t
cpu_time(void)
{
	struct rusage ru;

	(void) getrusage(RUSAGE_SELF, &ru);
	return ((hrtime_t)ru.ru_utime.tv_sec * NANOSEC +
	    ru.ru_utime.tv_usec * 1000 + (hrtime_t)ru.ru_stime.tv_sec *
	    NANOSEC + ru.ru_stime.tv_usec * 1000);
}

static void
wfi_phase(struct vcpu *vcpu, struct vm_entry *ventry, struct vm_exit *vexit,
    uint16_t phase)
{
	const char *wfis = "WFI traps";
	uint64_t w0, w1, tp10ms, ticks;
	hrtime_t t0, t1, c0, c1;

	w0 = test_get_stat(vcpu, wfis);
	c0 = cpu_time();
	t0 = gethrtime();
	if (test_run_to_hvc(vcpu, ventry, vexit) != phase)
		test_fail_vmexit(vexit);
	t1 = gethrtime();
	c1 = cpu_time();
	w1 = test_get_stat(vcpu, wfis);

	tp10ms = test_get_reg(vcpu, VM_REG_GUEST_X21);
	ticks = test_get_reg(vcpu, VM_REG_GUEST_X23);
	(void) printf("phase %u: expired after %lu ticks (%lu us), host %lld "
	    "us, cpu %lld us, WFI traps %lu\n", phase, ticks,
	    ticks * 10000 / tp10ms, (t1 - t0) / 1000, (c1 - c0) / 1000,
	    w1 - w0);
	if (ticks < tp10ms)
		test_fail_msg("WFI ended before the timer expired\n");
	if (t1 - t0 < MSEC2NSEC(10))
		test_fail_msg("host saw less than 10 ms\n");
	if (w1 - w0 == 0)
		test_fail_msg("the guest did not wait in WFI\n");
	/* A sleeping vCPU uses little CPU; a spinning one uses it all. */
	if (c1 - c0 > (t1 - t0) / 2)
		test_fail_msg("the vCPU spun instead of sleeping\n");
}

/*
 * WFI sleeps in the kernel until the earliest enabled, unmasked guest timer
 * expires, and exits to userspace when none is armed.
 */
int
main(int argc, char *argv[])
{
	const char *test_suite_name = basename(argv[0]);
	struct vmctx *ctx;
	struct vcpu *vcpu;
	struct vm_entry ventry = { 0 };
	struct vm_exit vexit = { 0 };
	int err;

	test_timeout(60);
	ctx = test_initialize(test_suite_name);
	if ((vcpu = vm_vcpu_open(ctx, 0)) == NULL)
		test_fail_errno(errno, "Could not open vcpu0");
	if ((err = test_setup_vcpu(vcpu, MEM_LOC_PAYLOAD)) != 0)
		test_fail_errno(err, "Could not initialize vcpu");

	expect_wfi_exit(vcpu, &ventry, &vexit);
	wfi_phase(vcpu, &ventry, &vexit, 1);
	wfi_phase(vcpu, &ventry, &vexit, 2);
	expect_wfi_exit(vcpu, &ventry, &vexit);
	if (test_run_to_hvc(vcpu, &ventry, &vexit) != 3)
		test_fail_vmexit(&vexit);
	test_pass();
}
