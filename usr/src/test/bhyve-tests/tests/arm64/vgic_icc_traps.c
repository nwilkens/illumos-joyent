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
#include <strings.h>
#include <unistd.h>

#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/sysmacros.h>
#include <sys/vmm.h>
#include <sys/vmm_dev.h>
#include <vmmapi.h>

#include "in_guest.h"
#include "payload_vectors.h"
#include "payload_vgic.h"

static const exc_expect_t cases[] = {
	{ 1, "ICC_SGI1R_EL1 read", VEC_HVC_CUR_SPX, 0 },
	{ 2, "ICH_VTR_EL2 read", VEC_HVC_CUR_SPX, 0 },
	{ 3, "ICC_SRE_EL2 read", VEC_HVC_CUR_SPX, 0 },
	{ 4, "ICH_HCR_EL2 write", VEC_HVC_CUR_SPX, 0 },
	{ 5, "ICC_IGRPEN1_EL3 read", VEC_HVC_CUR_SPX, 0 },
};

/*
 * The guest cannot reach the EL2 GIC registers, SGI writes that name no
 * vCPU are ignored, and an SGI to itself is delivered.
 */
int
main(int argc, char *argv[])
{
	const char *test_suite_name = basename(argv[0]);
	const char *traps = "system register traps emulated";
	struct vmctx *ctx;
	struct vcpu *vcpu;
	struct vm_entry ventry = { 0 };
	struct vm_exit vexit = { 0 };
	uint64_t t0, t1, r[7];
	uint16_t imm;
	int err;

	test_timeout(60);
	ctx = test_initialize(test_suite_name);
	test_attach_vgic(ctx);
	if ((vcpu = vm_vcpu_open(ctx, 0)) == NULL)
		test_fail_errno(errno, "Could not open vcpu0");
	if ((err = test_setup_vcpu(vcpu, MEM_LOC_PAYLOAD)) != 0)
		test_fail_errno(err, "Could not initialize vcpu");

	for (uint_t i = 0; i < ARRAY_SIZE(cases); i++) {
		imm = test_run_to_hvc(vcpu, &ventry, &vexit);
		test_check_exception(vcpu, &vexit, imm, &cases[i]);
	}
	t0 = test_get_stat(vcpu, traps);
	if ((imm = test_run_to_hvc(vcpu, &ventry, &vexit)) != 1)
		test_fail_msg("hvc #%u, expected hvc #1\n", imm);
	t1 = test_get_stat(vcpu, traps);

	for (uint_t i = 1; i < ARRAY_SIZE(r); i++)
		r[i] = test_get_reg(vcpu, VM_REG_GUEST_X0 + i);
	(void) printf("misdirected SGIs taken %lu; self SGI %lu taken %lu; "
	    "ICC_SRE_EL1 %lx ICC_IAR0_EL1 %lu ICC_CTLR_EL1 %lx; traps %lu\n",
	    r[1], r[2], r[3], r[4], r[5], r[6], t1 - t0);
	if (r[1] != 0)
		test_fail_msg("an SGI with no target was delivered\n");
	if (r[2] != 3 || r[3] != 1)
		test_fail_msg("the SGI to this vCPU was not delivered once\n");
	if ((r[4] & 1) == 0 || r[5] != 1023)
		test_fail_msg("wrong CPU interface state\n");
	if (t1 - t0 < 5)
		test_fail_msg("ICC_SGI1R_EL1 writes did not trap\n");
	test_pass();
}
