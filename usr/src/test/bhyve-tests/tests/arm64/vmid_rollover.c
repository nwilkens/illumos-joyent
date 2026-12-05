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

#define	ITERATIONS	10000

/*
 * Create and destroy many VMs, each with fresh pages behind the same GPA.  Run
 * with vmm_vmid_bits set to 4 so VMIDs roll over every few VMs: a stale
 * stage-2 TLB entry would let the guest read another VM's page.
 */
static void
run_one(uint_t iter)
{
	char name[VM_MAX_NAMELEN];
	struct vmctx *ctx;
	struct vcpu *vcpu;
	struct vm_entry ventry = { 0 };
	struct vm_exit vexit = { 0 };
	const uint64_t expect = 0x5a5a000000000000UL | iter;
	uint64_t *datap, x0;
	void *code;

	(void) snprintf(name, sizeof (name), "bhyve-test-vmid-%d-%u",
	    getpid(), iter);
	if (vm_create(name, 0) != 0)
		test_fail_errno(errno, "Could not create VM");
	if ((ctx = vm_open(name)) == NULL)
		test_fail_errno(errno, "Could not open VM");
	if (vm_setup_memory(ctx, MEM_SIZE_RAM, VM_MMAP_ALL) != 0)
		test_fail_errno(errno, "Could not set up memory");
	if ((code = vm_map_gpa(ctx, MEM_LOC_PAYLOAD, payload_size)) == NULL ||
	    (datap = vm_map_gpa(ctx, MEM_LOC_DATA, sizeof (*datap))) == NULL)
		test_fail_msg("Could not map guest memory\n");
	bcopy(payload_data, code, payload_size);
	*datap = expect;

	if ((vcpu = vm_vcpu_open(ctx, 0)) == NULL)
		test_fail_errno(errno, "Could not open vcpu0");
	if (test_setup_vcpu(vcpu, MEM_LOC_PAYLOAD) != 0)
		test_fail_errno(errno, "Could not initialize vcpu");
	while (test_run_vcpu(vcpu, &ventry, &vexit) == VEK_REENTR)
		;
	if (vexit.exitcode != VM_EXITCODE_HVC)
		test_fail_vmexit(&vexit);
	if ((x0 = test_get_reg(vcpu, VM_REG_GUEST_X0)) != expect)
		test_fail_msg("iteration %u read %lx, not %lx\n", iter, x0,
		    expect);

	vm_vcpu_close(vcpu);
	vm_destroy(ctx);
}

int
main(int argc, char *argv[])
{
	const char *test_suite_name = basename(argv[0]);
	uint_t iters = ITERATIONS;

	if (argc > 1)
		iters = (uint_t)strtoul(argv[1], NULL, 0);

	/*
	 * The harness VM keeps the VM count above zero, so the VMID allocator
	 * is not reset between iterations and must roll over instead.
	 */
	(void) test_initialize(test_suite_name);
	for (uint_t i = 0; i < iters; i++)
		run_one(i);
	(void) printf("%u create/run/destroy cycles\n", iters);
	test_pass();
}
