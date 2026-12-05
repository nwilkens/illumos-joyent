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
#include <sys/vmm.h>
#include <sys/vmm_dev.h>
#include <vmmapi.h>

#include "in_guest.h"

#define	ITERATIONS	1000
#define	HOSTILE		0xdead0000UL

/*
 * The guest loads TPIDR_EL1, TPIDR_EL0, TPIDRRO_EL0 and SP_EL0 with junk and
 * exits.  The host must run on undisturbed, and the guest must find its own
 * values again on each entry.
 */
int
main(int argc, char *argv[])
{
	const char *test_suite_name = basename(argv[0]);
	struct vmctx *ctx;
	struct vcpu *vcpu;
	struct vm_entry ventry = { 0 };
	struct vm_exit vexit = { 0 };
	uint64_t val;
	int err;

	ctx = test_initialize(test_suite_name);
	if ((vcpu = vm_vcpu_open(ctx, 0)) == NULL)
		test_fail_errno(errno, "Could not open vcpu0");
	if ((err = test_setup_vcpu(vcpu, MEM_LOC_PAYLOAD)) != 0)
		test_fail_errno(err, "Could not initialize vcpu");

	for (uint_t i = 0; i < ITERATIONS; i++) {
		while (test_run_vcpu(vcpu, &ventry, &vexit) == VEK_REENTR)
			;
		if (!vexit_match_mmio(&vexit, false, MMIO_TEST_ADDR, 8, &val))
			test_fail_vmexit(&vexit);
		if (val != HOSTILE)
			test_fail_msg("MMIO data %lx\n", val);
		if ((val = test_get_reg(vcpu, VM_REG_GUEST_TPIDR_EL1)) !=
		    HOSTILE)
			test_fail_msg("TPIDR_EL1 reads %lx\n", val);
		if ((val = test_get_reg(vcpu, VM_REG_GUEST_TPIDR_EL0)) !=
		    HOSTILE + 1)
			test_fail_msg("TPIDR_EL0 reads %lx\n", val);
		if ((val = test_get_reg(vcpu, VM_REG_GUEST_TPIDRRO_EL0)) !=
		    HOSTILE + 2)
			test_fail_msg("TPIDRRO_EL0 reads %lx\n", val);
		if ((val = test_get_reg(vcpu, VM_REG_GUEST_SP_EL0)) !=
		    HOSTILE + 3)
			test_fail_msg("SP_EL0 reads %lx\n", val);
		ventry_fulfill_mmio(&vexit, &ventry, 0);

		while (test_run_vcpu(vcpu, &ventry, &vexit) == VEK_REENTR)
			;
		if (vexit.exitcode != VM_EXITCODE_HVC)
			test_fail_vmexit(&vexit);
		if ((val = test_get_reg(vcpu, VM_REG_GUEST_X3)) != HOSTILE)
			test_fail_msg("guest x3 %lx after exit\n", val);
		/* Host work between entries: syscalls, stdio, the heap. */
		free(malloc(4096 + i));
		(void) getpid();
	}
	(void) printf("%u MMIO and HVC round trips, guest TPIDR_EL1 %lx\n",
	    ITERATIONS, HOSTILE);
	test_pass();
}
