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

#define	FSC_MASK	0x3f
#define	FSC_EXT_ABORT	0x10
#define	ISS_WNR		(1U << 6)
#define	ISS_ISV		(1U << 24)
#define	BEYOND_IPA	(1UL << 39)

/*
 * Guest accesses the vmm cannot emulate get a synchronous external abort:
 * MMIO without an instruction syndrome, instruction fetches outside RAM and
 * any access beyond the IPA space.  None of them exits to userspace, and
 * cache maintenance by VA on MMIO completes as a no-op.  (QEMU's TCG does not
 * fault such maintenance at stage 2, so the vmm may see none of it.)
 */
static const exc_expect_t cases[] = {
	{ 1, "LDP from MMIO", VEC_HVC_CUR_SPX, 0x25,
	    ISS_ISV | ISS_WNR | FSC_MASK, FSC_EXT_ABORT,
	    true, MMIO_TEST_ADDR },
	{ 2, "post-index STR to MMIO", VEC_HVC_CUR_SPX, 0x25,
	    ISS_ISV | ISS_WNR | FSC_MASK, ISS_WNR | FSC_EXT_ABORT,
	    true, MMIO_TEST_ADDR },
	{ 3, "fetch from MMIO", VEC_HVC_CUR_SPX, 0x21,
	    FSC_MASK, FSC_EXT_ABORT, true, MMIO_TEST_ADDR + 0x100 },
	{ 4, "load beyond IPA", VEC_HVC_CUR_SPX, 0x25,
	    ISS_WNR | FSC_MASK, FSC_EXT_ABORT, true, BEYOND_IPA },
	{ 5, "fetch beyond IPA", VEC_HVC_CUR_SPX, 0x21,
	    FSC_MASK, FSC_EXT_ABORT, true, BEYOND_IPA },
	{ 7, "LDP from MMIO at EL0", VEC_HVC_LOWER, 0x24,
	    ISS_ISV | ISS_WNR | FSC_MASK, FSC_EXT_ABORT,
	    true, MMIO_TEST_ADDR },
	{ 8, "SVC at EL0", VEC_HVC_LOWER, 0x15, .ee_elr_off = 4 },
};

int
main(int argc, char *argv[])
{
	const char *test_suite_name = basename(argv[0]);
	struct vmctx *ctx;
	struct vcpu *vcpu;
	struct vm_entry ventry = { 0 };
	struct vm_exit vexit = { 0 };
	uint64_t abort0, abort1, cm0, cm1;
	uint16_t imm;
	int err;

	test_timeout(60);
	ctx = test_initialize(test_suite_name);
	if ((vcpu = vm_vcpu_open(ctx, 0)) == NULL)
		test_fail_errno(errno, "Could not open vcpu0");
	if ((err = test_setup_vcpu(vcpu, MEM_LOC_PAYLOAD)) != 0)
		test_fail_errno(err, "Could not initialize vcpu");

	abort0 = test_get_stat(vcpu, "external aborts injected");
	cm0 = test_get_stat(vcpu, "cache maintenance on MMIO skipped");
	for (uint_t i = 0; i < ARRAY_SIZE(cases); i++) {
		imm = test_run_to_hvc(vcpu, &ventry, &vexit);
		test_check_exception(vcpu, &vexit, imm, &cases[i]);
	}
	if ((imm = test_run_to_hvc(vcpu, &ventry, &vexit)) != 1)
		test_fail_msg("hvc #%u, expected the final hvc #1\n", imm);
	abort1 = test_get_stat(vcpu, "external aborts injected");
	cm1 = test_get_stat(vcpu, "cache maintenance on MMIO skipped");
	(void) printf("aborts injected %lu, MMIO cache maintenance skipped "
	    "%lu\n", abort1 - abort0, cm1 - cm0);
	if (abort1 - abort0 != ARRAY_SIZE(cases) - 1)
		test_fail_msg("not every abort came from the vmm\n");
	if ((cm1 - cm0 != 0 && cm1 - cm0 != 2) ||
	    test_get_reg(vcpu, VM_REG_GUEST_X10) != 1)
		test_fail_msg("cache maintenance on MMIO did not complete\n");
	test_pass();
}
