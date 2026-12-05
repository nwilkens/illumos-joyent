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
 * Guest generic timers.
 *
 * The virtual timer is the hardware EL1 virtual timer, offset by the VM's
 * CNTVOFF_EL2 and saved and restored by the world switch, which also disables
 * it on every exit so it cannot interrupt the host.  The physical counter and
 * timer trap (CNTHCTL_EL2.{EL1PCTEN,EL1PTEN} are clear) and are emulated here
 * on the same offset count, so the guest never sees the host's counter.
 *
 * With a virtual GIC the timers drive PPI 27 (virtual) and PPI 30
 * (physical).  Without one the timers are polled through ISTATUS, and a WFI
 * sleeps in the kernel until the earliest enabled, unmasked timer expires.
 */

#include <sys/types.h>
#include <sys/systm.h>
#include <sys/sysmacros.h>
#include <sys/errno.h>
#include <sys/time.h>
#include <asm/controlregs.h>

#include "vmm_hyp.h"

/* CRm and op2 of the op0=3, op1=3, CRn=14 registers, as (CRm << 3) | op2 */
#define	VT_CNTPCT_EL0		((0 << 3) | 1)
#define	VT_CNTP_TVAL_EL0	((2 << 3) | 0)
#define	VT_CNTP_CTL_EL0		((2 << 3) | 1)
#define	VT_CNTP_CVAL_EL0	((2 << 3) | 2)
#define	VT_CNTV_TVAL_EL0	((3 << 3) | 0)
#define	VT_CNTV_CTL_EL0		((3 << 3) | 1)
#define	VT_CNTV_CVAL_EL0	((3 << 3) | 2)

/* A WFI sleeps at most this long before the guest resumes. */
#define	VT_MAX_WAIT_SEC		60

static uint64_t vtimer_freq;

int
vmm_vtimer_init(void)
{
	vtimer_freq = read_cntfrq() & UINT32_MAX;
	return (vtimer_freq == 0 ? ENXIO : 0);
}

/* The guest's count, as both its virtual and its physical counter read. */
uint64_t
vmm_vtimer_count(const hypctx_t *hc)
{
	return (read_cntpct() - hc->hc_cntvoff);
}

static uint64_t
vtimer_ctl(uint64_t ctl, uint64_t cval, uint64_t now)
{
	ctl &= CNT_CTL_ENABLE | CNT_CTL_IMASK;
	if ((ctl & CNT_CTL_ENABLE) != 0 && now >= cval)
		ctl |= CNT_CTL_ISTATUS;
	return (ctl);
}

static void
vtimer_timer_access(uint64_t *ctlp, uint64_t *cvalp, uint_t op2, bool read,
    uint64_t now, uint64_t *valp)
{
	switch (op2) {
	case 0:		/* TVAL */
		if (read) {
			*valp = (*cvalp - now) & UINT32_MAX;
		} else {
			*cvalp = now +
			    (uint64_t)(int64_t)(int32_t)(*valp & UINT32_MAX);
		}
		break;
	case 1:		/* CTL */
		if (read)
			*valp = vtimer_ctl(*ctlp, *cvalp, now);
		else
			*ctlp = *valp & (CNT_CTL_ENABLE | CNT_CTL_IMASK);
		break;
	default:	/* CVAL */
		if (read)
			*valp = *cvalp;
		else
			*cvalp = *valp;
		break;
	}
}

/*
 * Emulate an access to a trapped counter or timer register: op0=3, op1=3,
 * CRn=14 and idx = (CRm << 3) | op2.  The physical ones always trap; the
 * virtual timer traps only while the world switch masks it.
 */
vmm_sysreg_res_t
vmm_vtimer_access(hypctx_t *hc, uint_t idx, bool read, uint64_t *valp)
{
	const uint64_t now = vmm_vtimer_count(hc);

	switch (idx) {
	case VT_CNTPCT_EL0:
		if (!read)
			return (VSR_UNDEF);
		*valp = now;
		return (VSR_DONE);
	case VT_CNTP_TVAL_EL0:
	case VT_CNTP_CTL_EL0:
	case VT_CNTP_CVAL_EL0:
		vtimer_timer_access(&hc->hc_cntp_ctl_el0,
		    &hc->hc_cntp_cval_el0, idx & 7, read, now, valp);
		return (VSR_DONE);
	case VT_CNTV_TVAL_EL0:
	case VT_CNTV_CTL_EL0:
	case VT_CNTV_CVAL_EL0:
		vtimer_timer_access(&hc->hc_cntv_ctl_el0,
		    &hc->hc_cntv_cval_el0, idx & 7, read, now, valp);
		return (VSR_DONE);
	default:
		return (VSR_UNDEF);
	}
}

/* Rounded up, so a sleep never ends before the timer condition holds. */
static hrtime_t
vtimer_ticks_to_ns(uint64_t ticks)
{
	return ((hrtime_t)((ticks / vtimer_freq) * NANOSEC +
	    ((ticks % vtimer_freq) * NANOSEC + vtimer_freq - 1) / vtimer_freq));
}

/* The VT_LINE_ bits of the timers whose interrupt output is asserted */
uint_t
vmm_vtimer_lines(const hypctx_t *hc)
{
	const uint64_t now = vmm_vtimer_count(hc);
	uint_t lines = 0;

	if ((hc->hc_cntv_ctl_el0 & (CNT_CTL_ENABLE | CNT_CTL_IMASK)) ==
	    CNT_CTL_ENABLE && now >= hc->hc_cntv_cval_el0)
		lines |= VT_LINE_VTIMER;
	if ((hc->hc_cntp_ctl_el0 & (CNT_CTL_ENABLE | CNT_CTL_IMASK)) ==
	    CNT_CTL_ENABLE && now >= hc->hc_cntp_cval_el0)
		lines |= VT_LINE_PTIMER;
	return (lines);
}

/*
 * When the guest waits for an interrupt, find the earliest time one of its
 * timers would raise one.  With future set, timers that have already expired
 * are left out.  Returns false if no timer counts.
 */
bool
vmm_vtimer_deadline(const hypctx_t *hc, bool future, hrtime_t *deadlinep)
{
	const uint64_t ctl[2] = { hc->hc_cntv_ctl_el0, hc->hc_cntp_ctl_el0 };
	const uint64_t cval[2] = { hc->hc_cntv_cval_el0, hc->hc_cntp_cval_el0 };
	const uint64_t now = vmm_vtimer_count(hc);
	uint64_t ticks = VT_MAX_WAIT_SEC * vtimer_freq;
	bool armed = false;

	for (uint_t i = 0; i < ARRAY_SIZE(ctl); i++) {
		if ((ctl[i] & (CNT_CTL_ENABLE | CNT_CTL_IMASK)) !=
		    CNT_CTL_ENABLE || (future && cval[i] <= now))
			continue;
		armed = true;
		ticks = MIN(ticks, (cval[i] > now) ? cval[i] - now : 0);
	}
	if (!armed)
		return (false);
	*deadlinep = gethrtime() + vtimer_ticks_to_ns(ticks);
	return (true);
}
