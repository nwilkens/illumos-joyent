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
#include "payload_vgic.h"

#define	NIRQ		1000

static struct vmctx *ctx;
static volatile uint64_t *guest_count;

/* Pulse SPI 40 each time the guest has taken the previous one. */
static void *
kicker(void *arg __unused)
{
	for (uint64_t i = 0; i < NIRQ; i++) {
		hrtime_t t = gethrtime();

		while (*guest_count != i) {
			if (gethrtime() - t > SEC2NSEC(10)) {
				test_fail_msg("SPI %lu not taken in 10 s\n",
				    i);
			}
		}
		if (vm_pulse_irq(ctx, 40) != 0)
			test_fail_errno(errno, "Could not pulse SPI 40");
	}
	return (NULL);
}

/*
 * SPIs injected from another thread reach a vCPU that spins in the guest,
 * which must be kicked out to take each one.  A level-triggered SPI is
 * taken once while asserted and not again after it is deasserted.
 */
int
main(int argc, char *argv[])
{
	const char *test_suite_name = basename(argv[0]);
	struct vcpu *vcpu;
	struct vm_entry ventry = { 0 };
	struct vm_exit vexit = { 0 };
	uint64_t e0, e1, i0, i1, n, val;
	pthread_t tid;
	hrtime_t t0, t1;
	int err;

	test_timeout(120);
	ctx = test_initialize(test_suite_name);
	test_attach_vgic(ctx);
	if ((vcpu = vm_vcpu_open(ctx, 0)) == NULL)
		test_fail_errno(errno, "Could not open vcpu0");
	if ((err = test_setup_vcpu(vcpu, MEM_LOC_PAYLOAD)) != 0)
		test_fail_errno(err, "Could not initialize vcpu");
	guest_count = vm_map_gpa(ctx, MEM_LOC_DATA, sizeof (uint64_t));
	if (guest_count == NULL)
		test_fail_msg("Could not map the data page\n");

	if (test_run_to_hvc(vcpu, &ventry, &vexit) != 1)
		test_fail_vmexit(&vexit);
	e0 = test_get_stat(vcpu, "guest exits");
	i0 = test_get_stat(vcpu, "guest exits for an IRQ or FIQ");
	t0 = gethrtime();
	if ((err = pthread_create(&tid, NULL, kicker, NULL)) != 0)
		test_fail_errno(err, "Could not start the kicker");
	if (test_run_to_hvc(vcpu, &ventry, &vexit) != 2)
		test_fail_vmexit(&vexit);
	t1 = gethrtime();
	(void) pthread_join(tid, NULL);
	e1 = test_get_stat(vcpu, "guest exits");
	i1 = test_get_stat(vcpu, "guest exits for an IRQ or FIQ");

	n = test_get_reg(vcpu, VM_REG_GUEST_X25);
	(void) printf("%lu SPIs in %lld ms while spinning (%lu loops), "
	    "exits %lu (IRQ %lu), other INTIDs %lu\n", n, (t1 - t0) / 1000000,
	    test_get_reg(vcpu, VM_REG_GUEST_X23), e1 - e0, i1 - i0,
	    test_get_reg(vcpu, VM_REG_GUEST_X26));
	if (n != NIRQ || test_get_reg(vcpu, VM_REG_GUEST_X26) != 0)
		test_fail_msg("wrong interrupts\n");
	if (e1 - e0 > 2 * n)
		test_fail_msg("more than 2 exits per interrupt\n");

	if (vm_assert_irq(ctx, 41) != 0)
		test_fail_errno(errno, "Could not assert SPI 41");
	while (test_run_vcpu(vcpu, &ventry, &vexit) == VEK_REENTR)
		;
	if (!vexit_match_mmio(&vexit, false, MMIO_TEST_ADDR, 4, &val))
		test_fail_vmexit(&vexit);
	if (vm_deassert_irq(ctx, 41) != 0)
		test_fail_errno(errno, "Could not deassert SPI 41");
	ventry_fulfill_mmio(&vexit, &ventry, 0);
	if (test_run_to_hvc(vcpu, &ventry, &vexit) != 3)
		test_fail_vmexit(&vexit);
	(void) printf("level SPI 41 taken %lu time(s)\n",
	    test_get_reg(vcpu, VM_REG_GUEST_X28));
	if (val != 1 || test_get_reg(vcpu, VM_REG_GUEST_X28) != 1)
		test_fail_msg("SPI 41 not taken exactly once\n");
	test_pass();
}
