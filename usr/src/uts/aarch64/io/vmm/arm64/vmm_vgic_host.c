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
 * Host side of the virtual GICv3: the properties of the hardware's virtual
 * CPU interface, and the host handlers for the maintenance interrupt and the
 * guest timer PPIs.  The handlers do nothing; the exit the interrupt causes is
 * the point.  Before they are registered, every CPU is cleared of list
 * registers and guest timers that could raise those PPIs, and so is any CPU
 * that comes online later.
 */

#include <sys/types.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysmacros.h>
#include <sys/errno.h>
#include <sys/cmn_err.h>
#include <sys/cpuvar.h>
#include <sys/x_call.h>
#include <sys/avintr.h>
#include <sys/sunddi.h>
#include <sys/sunndi.h>
#include <sys/hyp_caps.h>
#include <sys/hypregs.h>
#include <sys/gic.h>
#include <sys/syspic.h>
#include <sys/syspic_impl.h>
#include <asm/hypregs.h>
#include <asm/controlregs.h>

#include "vmm_hyp.h"
#include "vmm_vgic.h"

#define	VGIC_HOST_IPL		12
#define	VGIC_MAINT_DEFAULT	25

uint_t vgic_nlr;
uint8_t vgic_primask;
uint_t vgic_prebits;
uint_t vgic_naprs;

static kmutex_t vgic_setup_lock;
static int vgic_setup_state;	/* 0 not tried, 1 ready, -1 failed */
static int vgic_host_ppis[3];
static uint_t vgic_nhost_ppis;

static uint_t
vgic_host_intr(caddr_t arg1 __unused, caddr_t arg2 __unused)
{
	return (DDI_INTR_CLAIMED);
}

/* Leave nothing on a CPU that could raise a vGIC or guest timer PPI. */
static int
vgic_quiesce_cpu(xc_arg_t arg1 __unused, xc_arg_t arg2 __unused,
    xc_arg_t arg3 __unused)
{
	write_ich_hcr_el2(0);
	for (uint_t i = 0; i < vgic_nlr; i++)
		write_ich_lr_el2(i, 0);
	write_cntv_ctl_el02(0);
	write_cntp_ctl_el02(0);
	isb();
	return (0);
}

static void
vgic_quiesce(cpuset_t set)
{
	kpreempt_disable();
	xc_call(0, 0, 0, CPUSET2BV(set), vgic_quiesce_cpu);
	kpreempt_enable();
}

/* Called with cpu_lock held. */
static int
vgic_cpu_setup(cpu_setup_t what, int cpuid, void *arg __unused)
{
	cpuset_t set;

	if (what == CPU_ON) {
		CPUSET_ONLY(set, cpuid);
		vgic_quiesce(set);
	}
	return (0);
}

int
vmm_vgic_init(void)
{
	const uint_t pri = hyp_ich_pri_bits();
	const uint_t pre = hyp_ich_pre_bits();

	mutex_init(&vgic_setup_lock, NULL, MUTEX_DEFAULT, NULL);
	vgic_setup_state = 0;
	vgic_nhost_ppis = 0;
	vgic_nlr = 0;
	if (pri >= 5 && pri <= 8 && pre >= 5 && pre <= 7 && pre <= pri) {
		vgic_nlr = MIN(hyp_ich_lrs(), ICH_LR_MAX);
		vgic_primask = (uint8_t)(0xffU << (8 - pri));
		vgic_prebits = pre;
		vgic_naprs = 1U << (pre - 5);
	}
	return (0);
}

static void
vgic_remove_host_ppis(void)
{
	for (uint_t i = 0; i < vgic_nhost_ppis; i++) {
		rem_avintr(NULL, VGIC_HOST_IPL, vgic_host_intr,
		    vgic_host_ppis[i]);
	}
	vgic_nhost_ppis = 0;
}

void
vmm_vgic_fini(void)
{
	if (vgic_setup_state == 1) {
		mutex_enter(&cpu_lock);
		unregister_cpu_setup_func(vgic_cpu_setup, NULL);
		mutex_exit(&cpu_lock);
	}
	vgic_remove_host_ppis();
	mutex_destroy(&vgic_setup_lock);
}

static int
vgic_find_maint(dev_info_t *dip, void *arg)
{
	int *intidp = arg;
	int v;

	v = ddi_prop_get_int(DDI_DEV_T_ANY, dip, DDI_PROP_DONTPASS,
	    GIC_PROP_VGIC_MAINT_INTID, -1);
	if (v < 0)
		return (DDI_WALK_CONTINUE);
	*intidp = v;
	return (DDI_WALK_TERMINATE);
}

static bool
vgic_add_host_ppi(int intid)
{
	syspic_intr_state_t *state;
	int ok;

	state = syspic_get_state(intid);
	state->si_edge_triggered = B_FALSE;
	state->si_prio = VGIC_HOST_IPL;
	if (syspic_config_irq(intid, B_FALSE) != DDI_SUCCESS) {
		syspic_remove_state(intid);
		mutex_exit(&syspic_intrs_lock);
		return (false);
	}
	ok = add_avintr(NULL, VGIC_HOST_IPL, vgic_host_intr, "vmm_vgic",
	    intid, NULL, NULL, NULL, NULL);
	if (ok == 0)
		syspic_remove_state(intid);
	mutex_exit(&syspic_intrs_lock);
	if (ok == 0)
		return (false);
	vgic_host_ppis[vgic_nhost_ppis++] = intid;
	return (true);
}

/*
 * Register the host handlers on first use, from an ioctl, where walking the
 * device tree for the maintenance INTID cannot deadlock against attach.  The
 * CPU setup callback goes in under cpu_lock together with the quiesce of the
 * online CPUs, so no CPU can come online between the two.
 */
int
vgic_host_setup(void)
{
	int maint = VGIC_MAINT_DEFAULT;
	dev_info_t *root;
	int err;

	mutex_enter(&vgic_setup_lock);
	if (vgic_setup_state != 0)
		goto out;
	vgic_setup_state = -1;
	if (vgic_nlr == 0)
		goto out;

	root = ddi_root_node();
	ndi_devi_enter(root);
	ddi_walk_devs(ddi_get_child(root), vgic_find_maint, &maint);
	ndi_devi_exit(root);
	if (maint < 16 || maint > 31 || maint == VGIC_PPI_VTIMER ||
	    maint == VGIC_PPI_PTIMER) {
		cmn_err(CE_WARN, "vmm: vGIC maintenance interrupt %d is not "
		    "usable", maint);
		goto out;
	}

	mutex_enter(&cpu_lock);
	vgic_quiesce(cpu_ready_set);
	register_cpu_setup_func(vgic_cpu_setup, NULL);
	mutex_exit(&cpu_lock);

	if (!vgic_add_host_ppi(maint) ||
	    !vgic_add_host_ppi(VGIC_PPI_VTIMER) ||
	    !vgic_add_host_ppi(VGIC_PPI_PTIMER)) {
		cmn_err(CE_WARN, "vmm: cannot take vGIC host interrupts");
		vgic_remove_host_ppis();
		mutex_enter(&cpu_lock);
		unregister_cpu_setup_func(vgic_cpu_setup, NULL);
		mutex_exit(&cpu_lock);
		goto out;
	}
	vgic_setup_state = 1;
out:
	err = (vgic_setup_state == 1) ? 0 : ENOTSUP;
	mutex_exit(&vgic_setup_lock);
	return (err);
}
