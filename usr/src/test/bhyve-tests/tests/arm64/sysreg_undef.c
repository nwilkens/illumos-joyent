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
#include <sys/sysmacros.h>
#include <sys/vmm.h>
#include <sys/vmm_dev.h>
#include <vmmapi.h>

#include "in_guest.h"
#include "payload_vectors.h"

/*
 * Registers and instructions the vmm does not offer the guest must raise an
 * undefined instruction exception in the guest, at the right vector and with
 * the syndrome the architecture gives, from EL1h, EL1t and EL0.  Registers
 * the vmm emulates as RAZ/WI must not trap into the guest.
 */
static const exc_expect_t cases[] = {
	{ 1, "IMPDEF read", VEC_HVC_CUR_SPX, 0 },
	{ 2, "IMPDEF write", VEC_HVC_CUR_SPX, 0 },
	{ 3, "MPAM1_EL1 write", VEC_HVC_CUR_SPX, 0 },
	{ 4, "MPAM0_EL1 write", VEC_HVC_CUR_SPX, 0 },
	{ 5, "MPAM1_EL1 read", VEC_HVC_CUR_SPX, 0 },
	{ 6, "MPAMIDR_EL1 read", VEC_HVC_CUR_SPX, 0 },
	{ 7, "PMCR_EL0 write", VEC_HVC_CUR_SPX, 0 },
	{ 8, "PMCCNTR_EL0 read", VEC_HVC_CUR_SPX, 0 },
	{ 9, "DBGBVR2_EL1 read", VEC_HVC_CUR_SPX, 0 },
	{ 10, "CNTPCTSS_EL0 read", VEC_HVC_CUR_SPX, 0 },
	{ 11, "WFIT", VEC_HVC_CUR_SPX, 0, .ee_optional = true },
	{ 12, "SVE at EL1", VEC_HVC_CUR_SPX, 0 },
	{ 13, "PACIA", VEC_HVC_CUR_SPX, 0 },
	{ 14, "SVE at EL0", VEC_HVC_LOWER, 0 },
	{ 15, "SVC at EL0", VEC_HVC_LOWER, 0x15, .ee_elr_off = 4 },
	{ 16, "IMPDEF read at EL1t", VEC_HVC_CUR_SP0, 0 },
};

int
main(int argc, char *argv[])
{
	const char *test_suite_name = basename(argv[0]);
	struct vmctx *ctx;
	struct vcpu *vcpu;
	struct vm_entry ventry = { 0 };
	struct vm_exit vexit = { 0 };
	uint64_t undef0, undef1, r[11];
	uint16_t imm;
	int err;

	test_timeout(60);
	ctx = test_initialize(test_suite_name);
	if ((vcpu = vm_vcpu_open(ctx, 0)) == NULL)
		test_fail_errno(errno, "Could not open vcpu0");
	if ((err = test_setup_vcpu(vcpu, MEM_LOC_PAYLOAD)) != 0)
		test_fail_errno(err, "Could not initialize vcpu");

	undef0 = test_get_stat(vcpu,
	    "undefined instruction exceptions injected");
	/*
	 * WFIT is UNDEFINED without FEAT_WFxT; with it, the instruction
	 * completes even though the guest's ID registers hide the feature.
	 */
	imm = test_run_to_hvc(vcpu, &ventry, &vexit);
	for (uint_t i = 0; i < ARRAY_SIZE(cases); i++) {
		if (cases[i].ee_optional &&
		    test_get_reg(vcpu, VM_REG_GUEST_X18) != cases[i].ee_case) {
			(void) printf("case %u %s: completed\n",
			    cases[i].ee_case, cases[i].ee_name);
			continue;
		}
		test_check_exception(vcpu, &vexit, imm, &cases[i]);
		if (i + 1 < ARRAY_SIZE(cases))
			imm = test_run_to_hvc(vcpu, &ventry, &vexit);
	}
	if ((imm = test_run_to_hvc(vcpu, &ventry, &vexit)) != 1)
		test_fail_msg("hvc #%u, expected the final hvc #1\n", imm);
	undef1 = test_get_stat(vcpu,
	    "undefined instruction exceptions injected");
	(void) printf("injected UNDEF: %lu (the rest came from hardware)\n",
	    undef1 - undef0);

	for (uint_t i = 0; i < ARRAY_SIZE(r); i++)
		r[i] = test_get_reg(vcpu, VM_REG_GUEST_X0 + i);
	(void) printf("ACTLR %lx DBGBVR0 %lx OSLSR %lx/%lx CSSELR %lx "
	    "MDSCR %lx CTR %lx CLIDR %lx CCSIDR %lx\n", r[0], r[1], r[2], r[3],
	    r[4], r[5], r[6], r[7], r[8]);
	if (r[0] != 0 || r[1] != 0 || r[5] != 0)
		test_fail_msg("a RAZ/WI register kept a value\n");
	if (r[2] != 0xa || r[3] != 0x8)
		test_fail_msg("OS lock state is wrong\n");
	if (r[4] != 2)
		test_fail_msg("CSSELR_EL1 did not keep its value\n");
	if ((r[6] & (1UL << 31)) == 0 || r[7] == 0 || r[8] == 0)
		test_fail_msg("cache ID registers are not plausible\n");
	if (r[10] != 1)
		test_fail_msg("set/way maintenance did not complete\n");
	test_pass();
}
