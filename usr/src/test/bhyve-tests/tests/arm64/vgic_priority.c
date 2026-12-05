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
#include "payload_vgic.h"

/* Priorities of SPIs 32-47, as the payload sets them */
static const uint8_t prio[16] = {
	0xa0, 0x20, 0xe0, 0x40, 0x80, 0x00, 0xc0, 0x60,
	0x58, 0x18, 0x98, 0x38, 0xd8, 0x08, 0x78, 0xb8,
};

static void
check_order(const uint32_t *log, uint_t first, const char *what)
{
	(void) printf("%s:", what);
	for (uint_t i = 0; i < 8; i++)
		(void) printf(" %u", log[i]);
	(void) printf("\n");

	for (uint_t i = 0; i < 8; i++) {
		if (log[i] < first || log[i] >= first + 8)
			test_fail_msg("INTID %u is not one of %u-%u\n",
			    log[i], first, first + 7);
		for (uint_t j = 0; j < i; j++) {
			if (log[j] == log[i])
				test_fail_msg("INTID %u taken twice\n",
				    log[i]);
			if (prio[log[j] - 32] > prio[log[i] - 32])
				test_fail_msg("INTID %u (priority %x) before "
				    "%u (%x)\n", log[j], prio[log[j] - 32],
				    log[i], prio[log[i] - 32]);
		}
	}
}

/*
 * Eight pending SPIs, twice the list registers of the DGX Spark and QEMU,
 * are delivered in priority order, whether the guest makes them pending or
 * the host injects them.
 */
int
main(int argc, char *argv[])
{
	const char *test_suite_name = basename(argv[0]);
	struct vmctx *ctx;
	struct vcpu *vcpu;
	struct vm_entry ventry = { 0 };
	struct vm_exit vexit = { 0 };
	const uint32_t *log;
	uint64_t i0, i1;
	int err;

	test_timeout(120);
	ctx = test_initialize(test_suite_name);
	test_attach_vgic(ctx);
	if ((vcpu = vm_vcpu_open(ctx, 0)) == NULL)
		test_fail_errno(errno, "Could not open vcpu0");
	if ((err = test_setup_vcpu(vcpu, MEM_LOC_PAYLOAD)) != 0)
		test_fail_errno(err, "Could not initialize vcpu");
	if ((log = vm_map_gpa(ctx, MEM_LOC_DATA, 0x40)) == NULL)
		test_fail_msg("Could not map the data page\n");

	i0 = test_get_stat(vcpu, "guest exits for an IRQ or FIQ");
	if (test_run_to_hvc(vcpu, &ventry, &vexit) != 1)
		test_fail_vmexit(&vexit);
	i1 = test_get_stat(vcpu, "guest exits for an IRQ or FIQ");
	(void) printf("taken %lu, IRQ exits %lu\n",
	    test_get_reg(vcpu, VM_REG_GUEST_X25), i1 - i0);
	check_order(log, 32, "GICD_ISPENDR1");

	/* SPI 40 is pulsed last so arrival order is not priority order. */
	for (uint32_t irq = 47; irq >= 40; irq--) {
		if (vm_pulse_irq(ctx, irq) != 0)
			test_fail_errno(errno, "Could not pulse an SPI");
	}
	i0 = i1;
	if (test_run_to_hvc(vcpu, &ventry, &vexit) != 2)
		test_fail_vmexit(&vexit);
	i1 = test_get_stat(vcpu, "guest exits for an IRQ or FIQ");
	(void) printf("taken %lu, IRQ exits %lu\n",
	    test_get_reg(vcpu, VM_REG_GUEST_X25), i1 - i0);
	check_order(log + 8, 40, "VM_PULSE_IRQ");
	if (test_get_reg(vcpu, VM_REG_GUEST_X25) != 16)
		test_fail_msg("extra interrupts\n");
	test_pass();
}
