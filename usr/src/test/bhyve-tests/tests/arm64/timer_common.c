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

/*
 * Shared by the timer tests: the guest polls one of its timers until it
 * expires, masked and then unmasked (see payload_vtimer_poll.S).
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
#include "timer_common.h"

#define	CTL_ENABLE	0x1
#define	CTL_IMASK	0x2
#define	CTL_ISTATUS	0x4

/* Each phase spins about 2 ms; the host takes far fewer interrupts. */
#define	MAX_IRQ_EXITS	100

static void
poll_phase(struct vcpu *vcpu, struct vm_entry *ventry, struct vm_exit *vexit,
    uint16_t phase, uint64_t want_ctl)
{
	const char *irqs = "guest exits for an IRQ or FIQ";
	uint64_t irq0, irq1, freq, tpms, start, ticks, ctl;
	hrtime_t t0, t1;

	irq0 = test_get_stat(vcpu, irqs);
	t0 = gethrtime();
	if (test_run_to_hvc(vcpu, ventry, vexit) != phase)
		test_fail_vmexit(vexit);
	t1 = gethrtime();
	irq1 = test_get_stat(vcpu, irqs);

	freq = test_get_reg(vcpu, VM_REG_GUEST_X20);
	tpms = test_get_reg(vcpu, VM_REG_GUEST_X21);
	start = test_get_reg(vcpu, VM_REG_GUEST_X22);
	ticks = test_get_reg(vcpu, VM_REG_GUEST_X23);
	ctl = test_get_reg(vcpu, VM_REG_GUEST_X25);
	(void) printf("phase %u: freq %lu start %lu (%lu ms) expired after "
	    "%lu ticks (%lu us) ctl %lx host %lld us irq exits %lu\n", phase,
	    freq, start, start / tpms, ticks, ticks * 1000 / tpms,
	    ctl, (t1 - t0) / 1000, irq1 - irq0);

	if (freq == 0 || tpms == 0)
		test_fail_msg("no counter frequency\n");
	/* The guest's count started near zero, not at the host's. */
	if (start / freq > 60)
		test_fail_msg("guest count %lu is not offset\n", start);
	if (ticks < tpms || ticks > freq)
		test_fail_msg("timer expired after %lu ticks\n", ticks);
	if (t1 - t0 < MSEC2NSEC(1))
		test_fail_msg("host saw less than 1 ms\n");
	if (ctl != want_ctl)
		test_fail_msg("CTL %lx, expected %lx\n", ctl, want_ctl);
	if (irq1 - irq0 > MAX_IRQ_EXITS)
		test_fail_msg("%lu IRQ exits\n", irq1 - irq0);
}

void
timer_poll_main(const char *name)
{
	struct vmctx *ctx;
	struct vcpu *vcpu;
	struct vm_entry ventry = { 0 };
	struct vm_exit vexit = { 0 };
	int err;

	test_timeout(60);
	ctx = test_initialize(name);
	if ((vcpu = vm_vcpu_open(ctx, 0)) == NULL)
		test_fail_errno(errno, "Could not open vcpu0");
	if ((err = test_setup_vcpu(vcpu, MEM_LOC_PAYLOAD)) != 0)
		test_fail_errno(err, "Could not initialize vcpu");

	poll_phase(vcpu, &ventry, &vexit, 1,
	    CTL_ENABLE | CTL_IMASK | CTL_ISTATUS);
	poll_phase(vcpu, &ventry, &vexit, 2, CTL_ENABLE | CTL_ISTATUS);
	test_pass();
}
