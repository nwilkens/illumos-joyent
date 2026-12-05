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

/*
 * An MMIO write, an MMIO read answered by userspace, then an HVC exit with
 * the value read in x2.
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

	uint_t step = 0;
	for (;;) {
		if (test_run_vcpu(vcpu, &ventry, &vexit) == VEK_REENTR)
			continue;

		switch (step) {
		case 0:
			if (!vexit_match_mmio(&vexit, false, MMIO_TEST_ADDR, 8,
			    &val))
				test_fail_vmexit(&vexit);
			if (val != 0x1234)
				test_fail_msg("MMIO write of %lx, not 1234\n",
				    val);
			(void) printf("mmio write gpa %x size 8 data %lx\n",
			    MMIO_TEST_ADDR, val);
			ventry_fulfill_mmio(&vexit, &ventry, 0);
			break;
		case 1:
			if (!vexit_match_mmio(&vexit, true, MMIO_TEST_ADDR, 8,
			    NULL))
				test_fail_vmexit(&vexit);
			(void) printf("mmio read gpa %x size 8 -> 5678\n",
			    MMIO_TEST_ADDR);
			ventry_fulfill_mmio(&vexit, &ventry, 0x5678);
			break;
		case 2:
			if (vexit.exitcode != VM_EXITCODE_HVC)
				test_fail_vmexit(&vexit);
			val = test_get_reg(vcpu, VM_REG_GUEST_X2);
			(void) printf("hvc esr %lx x2 %lx\n",
			    vexit.u.hyp.esr, val);
			if (val != 0x5678)
				test_fail_msg("x2 is %lx, not 5678\n", val);
			test_pass();
		}
		step++;
	}
}
