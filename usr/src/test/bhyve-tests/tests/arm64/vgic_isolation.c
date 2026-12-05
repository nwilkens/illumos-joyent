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
#include <sys/processor.h>
#include <sys/procset.h>
#include <sys/vmm.h>
#include <sys/vmm_dev.h>
#include <vmmapi.h>

#include "in_guest.h"
#include "payload_vgic.h"

static struct vmctx *extra[2];

static void
destroy_extra(void)
{
	for (uint_t i = 0; i < 2; i++) {
		if (extra[i] != NULL)
			vm_destroy(extra[i]);
	}
}

static struct vmctx *
extra_vm(const char *test, char tag)
{
	char name[VM_MAX_NAMELEN];
	struct vmctx *c;
	void *dst;

	(void) snprintf(name, sizeof (name), "bhyve-test-%s-%c-%d", test, tag,
	    getpid());
	if (vm_create(name, 0) != 0 || (c = vm_open(name)) == NULL)
		test_fail_errno(errno, "Could not create a VM");
	if (vm_setup_memory(c, MEM_LOC_RAM, MEM_SIZE_RAM) != 0)
		test_fail_errno(errno, "Could not set up memory");
	if ((dst = vm_map_gpa(c, MEM_LOC_PAYLOAD, payload_size)) == NULL)
		test_fail_msg("Could not map the payload\n");
	bcopy(payload_data, dst, payload_size);
	return (c);
}

static struct vcpu *
start_vcpu(struct vmctx *c, uint64_t role)
{
	struct vcpu *vcpu;
	int err;

	if ((vcpu = vm_vcpu_open(c, 0)) == NULL)
		test_fail_errno(errno, "Could not open vcpu0");
	if ((err = test_setup_vcpu(vcpu, MEM_LOC_PAYLOAD)) != 0)
		test_fail_errno(err, "Could not initialize vcpu");
	if (vm_set_register(vcpu, VM_REG_GUEST_X0, role) != 0)
		test_fail_errno(errno, "Could not set x0");
	return (vcpu);
}

typedef struct mmio_answer {
	uint64_t	ma_addr;
	uint64_t	ma_val;
} mmio_answer_t;

/* Run to the given HVC, answering the expected MMIO reads. */
static void
run_to(struct vcpu *vcpu, uint16_t want, const mmio_answer_t *ma, uint_t n,
    uint_t *nmmio)
{
	struct vm_entry ventry = { 0 };
	struct vm_exit vexit = { 0 };

	for (;;) {
		uint_t i;

		while (test_run_vcpu(vcpu, &ventry, &vexit) == VEK_REENTR)
			;
		if (vexit.exitcode == VM_EXITCODE_HVC &&
		    (vexit.u.hyp.esr & 0xffff) == want)
			return;
		for (i = 0; i < n; i++) {
			if (vexit_match_mmio(&vexit, true, ma[i].ma_addr, 4,
			    NULL))
				break;
		}
		if (i == n)
			test_fail_vmexit(&vexit);
		(void) printf("MMIO exit: read of %lx\n", vexit.u.mmio.gpa);
		(*nmmio)++;
		ventry_fulfill_mmio(&vexit, &ventry, ma[i].ma_val);
	}
}

/*
 * A guest sees only its own vGIC.  Interrupt state left in the list
 * registers by one VM is gone when another VM runs on the same CPU, one VM's
 * distributor state is not another's, and a VM without a vGIC, or a vGIC
 * address it does not have, reaches userspace and never the host's GIC.
 */
int
main(int argc, char *argv[])
{
	const char *test_suite_name = basename(argv[0]);
	struct vmctx *a, *b, *c;
	struct vcpu *va, *vb, *vc;
	const mmio_answer_t ans_b[] = { { GICR_BASE + GICR_SIZE, 0x5a5a } };
	const mmio_answer_t ans_c[] = {
		{ GICD_BASE, 0x1234 },
		{ GICR_BASE + 8, 0x5678 },
	};
	uint64_t r[8];
	uint_t nmmio = 0;

	test_timeout(60);
	a = test_initialize(test_suite_name);
	(void) atexit(destroy_extra);
	b = extra[0] = extra_vm(test_suite_name, 'B');
	c = extra[1] = extra_vm(test_suite_name, 'C');
	test_attach_vgic(a);
	test_attach_vgic(b);

	if (processor_bind(P_LWPID, P_MYID, getcpuid(), NULL) != 0)
		test_fail_errno(errno, "Could not bind to a CPU");

	va = start_vcpu(a, 1);
	run_to(va, 1, NULL, 0, &nmmio);
	(void) printf("A: GICD_ISPENDR1 %lx\n", test_get_reg(va,
	    VM_REG_GUEST_X1));
	if (test_get_reg(va, VM_REG_GUEST_X1) != (1U << 18))
		test_fail_msg("SPI 50 is not pending in VM A\n");
	if (vm_pulse_irq(a, 51) != 0)
		test_fail_errno(errno, "Could not pulse SPI 51");

	vb = start_vcpu(b, 2);
	run_to(vb, 2, ans_b, 1, &nmmio);
	for (uint_t i = 1; i < 8; i++)
		r[i] = test_get_reg(vb, VM_REG_GUEST_X0 + i);
	(void) printf("B: HPPIR %lx IAR %lx RPR %lx ISPENDR1 %lx "
	    "ISENABLER1 %lx IPRIORITY50 %lx past GICR %lx\n", r[1], r[2],
	    r[3], r[4], r[5], r[6], r[7]);
	if (r[1] != 1023 || r[2] != 1023 || r[3] != 0xff)
		test_fail_msg("VM B's CPU interface sees VM A's state\n");
	if (r[4] != 0 || r[5] != 0 || r[6] != 0)
		test_fail_msg("VM B's distributor has VM A's state\n");
	if (r[7] != 0x5a5a || nmmio != 1)
		test_fail_msg("past the last frame was not an MMIO exit\n");

	if (vm_pulse_irq(c, 40) == 0 || errno != ENXIO)
		test_fail_msg("injection without a vGIC: %s\n",
		    strerror(errno));
	vc = start_vcpu(c, 3);
	run_to(vc, 3, ans_c, 2, &nmmio);
	for (uint_t i = 1; i < 5; i++)
		r[i] = test_get_reg(vc, VM_REG_GUEST_X0 + i);
	(void) printf("C: GICD %lx GICR %lx IAR %lx HPPIR %lx IRQs %lu\n",
	    r[1], r[2], r[3], r[4], test_get_reg(vc, VM_REG_GUEST_X8));
	if (r[1] != 0x1234 || r[2] != 0x5678 || nmmio != 3)
		test_fail_msg("VM C's GIC accesses did not reach userspace\n");
	if (r[3] != 1023 || r[4] != 1023 ||
	    test_get_reg(vc, VM_REG_GUEST_X8) != 0)
		test_fail_msg("VM C took an interrupt\n");
	test_pass();
}
