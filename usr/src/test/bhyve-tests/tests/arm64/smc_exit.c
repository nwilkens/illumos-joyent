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
 * SMC with the PSCI SYSTEM_OFF function ID must reach userspace as an SMC
 * exit and never EL3.
 */
int
main(int argc, char *argv[])
{
	const char *test_suite_name = basename(argv[0]);
	struct vmctx *ctx;
	struct vcpu *vcpu;
	struct vm_entry ventry = { 0 };
	struct vm_exit vexit = { 0 };
	uint64_t x0;
	int err;

	ctx = test_initialize(test_suite_name);
	if ((vcpu = vm_vcpu_open(ctx, 0)) == NULL)
		test_fail_errno(errno, "Could not open vcpu0");
	if ((err = test_setup_vcpu(vcpu, MEM_LOC_PAYLOAD)) != 0)
		test_fail_errno(err, "Could not initialize vcpu");

	while (test_run_vcpu(vcpu, &ventry, &vexit) == VEK_REENTR)
		;
	if (vexit.exitcode != VM_EXITCODE_SMC)
		test_fail_vmexit(&vexit);
	x0 = test_get_reg(vcpu, VM_REG_GUEST_X0);
	(void) printf("smc exit pc %lx esr %lx x0 %lx\n", vexit.pc,
	    vexit.u.hyp.esr, x0);
	if (x0 != 0x84000008)
		test_fail_msg("x0 is %lx\n", x0);
	if (vexit.pc != MEM_LOC_PAYLOAD + 12)
		test_fail_msg("pc %lx is not the smc\n", vexit.pc);
	test_pass();
}
