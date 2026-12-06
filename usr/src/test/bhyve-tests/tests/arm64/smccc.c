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

#define	NOT_SUPPORTED	0xffffffffffffffffUL
#define	VERSION_1_1	0x10001UL
#define	PSCI_VERSION	0x84000000UL
#define	PSCI_1_0	0x10000UL

static void
run_expect(struct vcpu *vcpu, struct vm_entry *ventry, struct vm_exit *vexit,
    int exitcode, uint16_t imm, uint64_t x0)
{
	uint64_t r0;

	while (test_run_vcpu(vcpu, ventry, vexit) == VEK_REENTR)
		;
	r0 = test_get_reg(vcpu, VM_REG_GUEST_X0);
	(void) printf("%s exit: pc %lx imm %lx x0 %lx\n",
	    vexit->exitcode == VM_EXITCODE_HVC ? "HVC" : "SMC", vexit->pc,
	    vexit->u.hyp.esr & 0xffff, r0);
	if (vexit->exitcode != exitcode || (vexit->u.hyp.esr & 0xffff) != imm ||
	    r0 != x0)
		test_fail_vmexit(vexit);
}

static bool
wa_ok(uint64_t feat, uint64_t call)
{
	if (feat == NOT_SUPPORTED)
		return (call == NOT_SUPPORTED);
	return ((feat == 0 || feat == 1) && call == 0);
}

/*
 * SMCCC_VERSION, SMCCC_ARCH_FEATURES and the workaround calls are answered in
 * the kernel through HVC #0 or SMC #0, and PSCI through HVC #0 only.  PSCI by
 * SMC, yielding calls and calls with another immediate exit to userspace.
 */
int
main(int argc, char *argv[])
{
	const char *test_suite_name = basename(argv[0]);
	struct vmctx *ctx;
	struct vcpu *vcpu;
	struct vm_entry ventry = { 0 };
	struct vm_exit vexit = { 0 };
	uint64_t r[28], n0, n1;
	int err;

	test_timeout(60);
	ctx = test_initialize(test_suite_name);
	if ((vcpu = vm_vcpu_open(ctx, 0)) == NULL)
		test_fail_errno(errno, "Could not open vcpu0");
	if ((err = test_setup_vcpu(vcpu, MEM_LOC_PAYLOAD)) != 0)
		test_fail_errno(err, "Could not initialize vcpu");

	n0 = test_get_stat(vcpu, "SMCCC calls handled in the kernel");
	if (test_run_to_hvc(vcpu, &ventry, &vexit) != 1)
		test_fail_vmexit(&vexit);
	n1 = test_get_stat(vcpu, "SMCCC calls handled in the kernel");
	for (uint_t i = 10; i < 28; i++)
		r[i] = test_get_reg(vcpu, VM_REG_GUEST_X0 + i);
	(void) printf("VERSION %lx/%lx x1-x3 %lx FEATURES %lx WA1 %lx WA2 %lx "
	    "WA3 %lx SOC_ID %lx PSCI %lx call WA1 %lx WA3 %lx unknown %lx "
	    "in-kernel %lu\n", r[10], r[12], r[11], r[13], r[14], r[15], r[16],
	    r[17], r[24], r[25], r[26], r[27], n1 - n0);
	if (r[10] != VERSION_1_1 || r[12] != VERSION_1_1 || r[11] != 0)
		test_fail_msg("SMCCC_VERSION is wrong\n");
	if (r[13] != 0 || r[15] != NOT_SUPPORTED || r[17] != NOT_SUPPORTED ||
	    r[24] != NOT_SUPPORTED || r[27] != NOT_SUPPORTED)
		test_fail_msg("SMCCC_ARCH_FEATURES is wrong\n");
	if (!wa_ok(r[14], r[25]) || !wa_ok(r[16], r[26]))
		test_fail_msg("workaround answers disagree\n");
	if (n1 - n0 != 11)
		test_fail_msg("%lu calls handled in the kernel\n", n1 - n0);

	run_expect(vcpu, &ventry, &vexit, VM_EXITCODE_SMC, 0, PSCI_VERSION);
	if (test_get_reg(vcpu, VM_REG_GUEST_X19) != PSCI_1_0)
		test_fail_msg("PSCI_VERSION through HVC is wrong\n");
	if (vm_set_register(vcpu, VM_REG_GUEST_X0, 0x10000) != 0)
		test_fail_errno(errno, "Could not set x0");
	run_expect(vcpu, &ventry, &vexit, VM_EXITCODE_SMC, 0, 1);
	if (vexit.pc != test_get_reg(vcpu, VM_REG_GUEST_PC) - 4)
		test_fail_msg("SMC exit pc is not the SMC\n");
	run_expect(vcpu, &ventry, &vexit, VM_EXITCODE_SMC, 1, 0x80000000UL);
	run_expect(vcpu, &ventry, &vexit, VM_EXITCODE_HVC, 2, 0x80000000UL);
	if (test_run_to_hvc(vcpu, &ventry, &vexit) != 3)
		test_fail_vmexit(&vexit);
	if (test_get_reg(vcpu, VM_REG_GUEST_X10) != 0x10000)
		test_fail_msg("PSCI result from userspace was lost\n");
	test_pass();
}
