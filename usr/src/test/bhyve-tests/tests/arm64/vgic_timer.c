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
#include "payload_vgic.h"

#define	NIRQ		10000

static const char *const stat_names[] = {
	"guest exits",
	"guest exits for an IRQ or FIQ",
	"WFI traps",
	"system register traps emulated",
	"WFI ended by a vGIC interrupt",
	"list registers reloaded before entry",
	"IRQ exits for vGIC maintenance or a guest timer",
};
#define	NSTATS	(sizeof (stat_names) / sizeof (stat_names[0]))

static void
read_stats(struct vcpu *vcpu, uint64_t *v)
{
	for (uint_t i = 0; i < NSTATS; i++)
		v[i] = test_get_stat(vcpu, stat_names[i]);
}

/*
 * The guest takes 10,000 virtual timer interrupts at 1 kHz, each after a
 * WFI: PPI 27 must arrive every time, and cost at most two exits.
 */
int
main(int argc, char *argv[])
{
	const char *test_suite_name = basename(argv[0]);
	struct vmctx *ctx;
	struct vcpu *vcpu;
	struct vm_entry ventry = { 0 };
	struct vm_exit vexit = { 0 };
	uint64_t s0[NSTATS], s1[NSTATS], n, bad, exits, host;
	hrtime_t t0, t1;
	int err;

	test_timeout(300);
	ctx = test_initialize(test_suite_name);
	test_attach_vgic(ctx);
	if ((vcpu = vm_vcpu_open(ctx, 0)) == NULL)
		test_fail_errno(errno, "Could not open vcpu0");
	if ((err = test_setup_vcpu(vcpu, MEM_LOC_PAYLOAD)) != 0)
		test_fail_errno(err, "Could not initialize vcpu");

	if (test_run_to_hvc(vcpu, &ventry, &vexit) != 1)
		test_fail_vmexit(&vexit);
	read_stats(vcpu, s0);
	t0 = gethrtime();
	if (test_run_to_hvc(vcpu, &ventry, &vexit) != 2)
		test_fail_vmexit(&vexit);
	t1 = gethrtime();
	read_stats(vcpu, s1);

	n = test_get_reg(vcpu, VM_REG_GUEST_X25);
	bad = test_get_reg(vcpu, VM_REG_GUEST_X26);
	/* IRQ exits for host interrupts are not the guest's doing. */
	host = (s1[1] - s0[1]) - (s1[6] - s0[6]);
	exits = s1[0] - s0[0] - host;
	(void) printf("%lu timer interrupts in %lld ms, %lu other (last "
	    "%lu)\n", n, (t1 - t0) / 1000000, bad,
	    test_get_reg(vcpu, VM_REG_GUEST_X27));
	(void) printf("exits %lu (%lu.%02lu per interrupt): IRQ %lu, WFI %lu, "
	    "sysreg %lu; WFI woken %lu, reloads %lu; host IRQs %lu\n", exits,
	    exits / n, (exits % n) * 100 / n, s1[6] - s0[6], s1[2] - s0[2],
	    s1[3] - s0[3], s1[4] - s0[4], s1[5] - s0[5], host);

	if (n != NIRQ || bad != 0)
		test_fail_msg("wrong interrupts\n");
	/*
	 * A WFI cut short for the host scheduler is repeated by the guest,
	 * so allow a few more on a busy host.
	 */
	if (exits > 2 * n + n / 50)
		test_fail_msg("more than 2 exits per interrupt\n");
	if (t1 - t0 < MSEC2NSEC(NIRQ))
		test_fail_msg("interrupts came before their deadlines\n");
	test_pass();
}
