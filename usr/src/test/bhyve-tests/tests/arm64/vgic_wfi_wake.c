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
#include <sys/resource.h>
#include <sys/vmm.h>
#include <sys/vmm_dev.h>
#include <vmmapi.h>

#include "in_guest.h"
#include "payload_vgic.h"

static struct vmctx *ctx;

static hrtime_t
cpu_time(void)
{
	struct rusage ru;

	(void) getrusage(RUSAGE_SELF, &ru);
	return ((hrtime_t)ru.ru_utime.tv_sec * NANOSEC +
	    ru.ru_utime.tv_usec * 1000 + (hrtime_t)ru.ru_stime.tv_sec *
	    NANOSEC + ru.ru_stime.tv_usec * 1000);
}

static void *
pulse_later(void *arg __unused)
{
	(void) usleep(200000);
	if (vm_pulse_irq(ctx, 42) != 0)
		test_fail_errno(errno, "Could not pulse SPI 42");
	return (NULL);
}

/*
 * A vCPU in WFI with no timer armed sleeps until an interrupt it would take
 * is injected from another thread, without exiting to userspace.  One below
 * the priority mask does not wake it.
 */
int
main(int argc, char *argv[])
{
	const char *test_suite_name = basename(argv[0]);
	struct vcpu *vcpu;
	struct vm_entry ventry = { 0 };
	struct vm_exit vexit = { 0 };
	uint64_t w0, w1, freq, slept, order;
	pthread_t tid;
	hrtime_t t0, t1, c0, c1;
	int err;

	test_timeout(60);
	ctx = test_initialize(test_suite_name);
	test_attach_vgic(ctx);
	if ((vcpu = vm_vcpu_open(ctx, 0)) == NULL)
		test_fail_errno(errno, "Could not open vcpu0");
	if ((err = test_setup_vcpu(vcpu, MEM_LOC_PAYLOAD)) != 0)
		test_fail_errno(err, "Could not initialize vcpu");

	w0 = test_get_stat(vcpu, "WFI ended by a vGIC interrupt");
	t0 = gethrtime();
	c0 = cpu_time();
	if ((err = pthread_create(&tid, NULL, pulse_later, NULL)) != 0)
		test_fail_errno(err, "Could not start the injector");
	if (test_run_to_hvc(vcpu, &ventry, &vexit) != 1)
		test_fail_vmexit(&vexit);
	c1 = cpu_time();
	t1 = gethrtime();
	(void) pthread_join(tid, NULL);
	w1 = test_get_stat(vcpu, "WFI ended by a vGIC interrupt");
	(void) printf("woken after %lld ms, cpu %lld ms, WFIs %lu, vGIC "
	    "wakeups %lu\n", (t1 - t0) / 1000000, (c1 - c0) / 1000000,
	    test_get_reg(vcpu, VM_REG_GUEST_X23), w1 - w0);
	if (test_get_reg(vcpu, VM_REG_GUEST_X25) != 1)
		test_fail_msg("SPI 42 not taken once\n");
	if (t1 - t0 < MSEC2NSEC(200) || w1 == w0)
		test_fail_msg("the WFI did not wait for SPI 42\n");
	if (c1 - c0 > (t1 - t0) / 2)
		test_fail_msg("the vCPU spun instead of sleeping\n");

	if (vm_pulse_irq(ctx, 42) != 0)
		test_fail_errno(errno, "Could not pulse SPI 42");
	if (test_run_to_hvc(vcpu, &ventry, &vexit) != 2)
		test_fail_vmexit(&vexit);
	freq = test_get_reg(vcpu, VM_REG_GUEST_X19);
	slept = test_get_reg(vcpu, VM_REG_GUEST_X21);
	order = test_get_reg(vcpu, VM_REG_GUEST_X28);
	(void) printf("masked SPI: slept %lu ms, HPPIR %lu, INTIDs %lx\n",
	    slept * 1000 / freq, test_get_reg(vcpu, VM_REG_GUEST_X24), order);
	if (slept * 10 < freq * 3)
		test_fail_msg("a masked SPI ended the WFI\n");
	if (test_get_reg(vcpu, VM_REG_GUEST_X24) != 42)
		test_fail_msg("SPI 42 was not left pending\n");
	/* 42 (phase 1), then 27, then 42 */
	if (order != 0x2a1b2a || test_get_reg(vcpu, VM_REG_GUEST_X27) != 0)
		test_fail_msg("wrong interrupts\n");
	test_pass();
}
