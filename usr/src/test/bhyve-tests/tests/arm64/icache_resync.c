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
#include <sys/vmm.h>
#include <sys/vmm_dev.h>
#include <vmmapi.h>

#include "in_guest.h"

#define	CODE_ADDR	(MEM_LOC_RAM + 0x9000)

/* movz x0, #imm; ret */
static void
write_func(struct vmctx *ctx, uint16_t imm)
{
	uint32_t *code = vm_map_gpa(ctx, CODE_ADDR, 8);

	if (code == NULL)
		test_fail_msg("cannot map %lx\n", CODE_ADDR);
	code[0] = 0xd2800000U | ((uint32_t)imm << 5);
	code[1] = 0xd65f03c0U;
}

/*
 * The guest's first instruction fetch from a page makes the instruction
 * cache coherent with what the host wrote to it, even when the guest mapped
 * the page earlier by reading it.
 */
int
main(int argc, char *argv[])
{
	const char *test_suite_name = basename(argv[0]);
	const char *execs = "execute permissions granted";
	struct vmctx *ctx;
	struct vcpu *vcpu;
	struct vm_entry ventry = { 0 };
	struct vm_exit vexit = { 0 };
	uint64_t e0, e1, x0;
	int err;

	test_timeout(60);
	ctx = test_initialize(test_suite_name);
	if ((vcpu = vm_vcpu_open(ctx, 0)) == NULL)
		test_fail_errno(errno, "Could not open vcpu0");
	if ((err = test_setup_vcpu(vcpu, MEM_LOC_PAYLOAD)) != 0)
		test_fail_errno(err, "Could not initialize vcpu");

	if (test_run_to_hvc(vcpu, &ventry, &vexit) != 1)
		test_fail_vmexit(&vexit);
	write_func(ctx, 0x1234);
	e0 = test_get_stat(vcpu, execs);
	if (test_run_to_hvc(vcpu, &ventry, &vexit) != 2)
		test_fail_vmexit(&vexit);
	e1 = test_get_stat(vcpu, execs);
	x0 = test_get_reg(vcpu, VM_REG_GUEST_X0);
	(void) printf("first call returned %lx, execute grants %lu\n", x0,
	    e1 - e0);
	if (x0 != 0x1234 || e1 - e0 != 1)
		test_fail_msg("the guest ran stale code\n");

	write_func(ctx, 0x5678);
	if (test_run_to_hvc(vcpu, &ventry, &vexit) != 3)
		test_fail_vmexit(&vexit);
	x0 = test_get_reg(vcpu, VM_REG_GUEST_X0);
	(void) printf("second call returned %lx\n", x0);
	if (x0 != 0x5678)
		test_fail_msg("guest cache maintenance had no effect\n");
	test_pass();
}
