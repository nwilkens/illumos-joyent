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
 * Virtual GICv3.
 *
 * The guest sees a GICv3 with one security state (GICD_CTLR.DS set) and
 * affinity routing, without LPIs or an ITS: a distributor and one
 * redistributor frame per vCPU, emulated in vmm_vgic_mmio.c at addresses that
 * userspace chooses (VM_ATTACH_VGIC) and never mapped in stage 2.  Every
 * interrupt is in Group 1.  The CPU interface is the hardware's virtual one
 * (the ICV_* registers, as HCR_EL2.{IMO,FMO} are set), fed through the list
 * registers.  SGIs come from trapped writes to ICC_SGI1R_EL1.  No list
 * register ever has the HW bit set, so a guest cannot deactivate a physical
 * interrupt.
 *
 * Interrupt state.  Each interrupt has a pending latch (edges, GICD_ISPENDR,
 * GICD_SETSPI_NSR), an input level (SPIs asserted from userspace and the
 * timer PPIs), an active bit, an enable, a priority and a trigger mode.  It is
 * pending if the latch is set or it is level-triggered and its input is high,
 * and deliverable if it is pending, enabled, and GICD_CTLR enables Group 1.
 *
 * vCPUs.  The interrupt state of a vCPU (vgic_cpu_t) is allocated when the
 * vCPU is created or, for each redistributor frame, when the vGIC is
 * attached, and lives as long as the VM.  vCPU n has frame n and the MPIDR
 * affinity vmm_vcpu_affinity(n).  GICD_IROUTER and SGIs can name only vCPUs
 * that have a frame; anything else names no vCPU.
 *
 * Queues.  Each vCPU has a bitmap of the interrupts routed to it that are
 * pending or active: its own SGIs and PPIs, and the SPIs whose GICD_IROUTER
 * names it.  vgic_irq_changed() keeps an interrupt's queue (vi_qcpu) in step
 * after every change.  An SPI routed to no vCPU is in no queue.  An active
 * interrupt stays in the queue of the vCPU that holds it until it is
 * deactivated, even if GICD_IROUTER changes, since only that vCPU's guest can
 * deactivate it.
 *
 * List registers.  Before entering the guest the vCPU thread flushes its
 * queue into the LRs: active interrupts first, then deliverable ones by
 * priority (lowest value first, then lowest INTID).  A loaded interrupt is
 * VI_INLR, and the LR holds its state until the sync after the exit folds the
 * LR back:
 *
 *	idle --(edge, ISPENDR, level high)--> pending --(flush)--> LR pending
 *	LR pending --(guest IAR)--> LR active --(guest EOI or DIR)--> LR invalid
 *	LR invalid --(sync)--> idle, or pending if the level is still high or
 *	    another edge came
 *
 * An edge latch moves into the LR at the flush and comes back at the sync if
 * the LR is still pending.  A level-triggered interrupt keeps its latch until
 * the guest acknowledges it.  When more interrupts wait than there are LRs,
 * the flush asks for a maintenance interrupt once no LR is pending (NPIE), or
 * once at most one LR is valid (UIE) when the LRs hold only active
 * interrupts.  An LR loaded with a high level also asks for one when the guest
 * deactivates it (LR.EOI), so the level is sampled again; with the level low
 * it does not, which keeps a timer interrupt at two exits.  Active interrupts
 * that do not fit are deactivated, highest priority first, as
 * ICH_HCR_EL2.EOIcount counts deactivations that found no LR (LRENPIE).
 *
 * Timers.  The virtual and physical timers drive the levels of PPI 27 and
 * PPI 30, sampled from the saved timer state at each flush and before a WFI
 * sleeps.  The host has handlers for those PPIs and for the maintenance PPI
 * that do nothing: the exit the interrupt causes is the point.  The world
 * switch disables both EL1 timers and clears ICH_HCR_EL2 on every exit, so
 * none of the three can fire into the host after that exit.
 *
 * SGIs.  A write to ICC_SGI1R_EL1 latches the SGI in each target vCPU that
 * exists and notifies it.  An SGI already latched and not yet loaded changes
 * nothing, so a vCPU that sends SGIs in a loop pokes each target at most once
 * per SGI the target takes.
 *
 * Delivery.  An injector (an ioctl, MMIO from any vCPU, an SGI) changes the
 * state under vg_lock and sets vc_dirty of the vCPU whose queue changed, then
 * drops the lock and notifies that vCPU: a running one is poked, which makes
 * it exit, and one waiting in WFI is woken.  The flush clears vc_dirty under
 * the lock and the run loop reads it again with DAIF masked, just before
 * entry, and flushes again if it is set.  A change after that read reaches a
 * vCPU that is already VCPU_RUNNING, so the poke is pending at entry and the
 * guest exits at once.  A vCPU in WFI checks for a deliverable interrupt under
 * its vCPU lock before it sleeps, and notification takes the same lock.
 *
 * Reads of the pending and active bits.  The state of an interrupt in an LR
 * of a running vCPU is in the hardware, not in vi_flags.  A read of
 * ISPENDR, ICPENDR, ISACTIVER or ICACTIVER that covers such an interrupt
 * (vgic_settle()) raises vg_freeze, notifies the vCPUs that hold one, and
 * waits until they have folded their LRs back.  The wait polls vc_held
 * without vg_lock, which the holders need for the sync: polling under the
 * lock can keep them from it.  While vg_freeze is raised a flush loads no LRs
 * and leaves vc_dirty set, so the vCPU does not enter the guest, and it does
 * not take vg_lock to find that out.  A vCPU holds LRs only between a flush
 * and the next sync, on its own thread with preemption disabled, so the wait
 * is short; it is bounded by VGIC_SETTLE_NS all the same, after which the
 * read reports the state saved at the holder's last sync.
 *
 * Locking.  vg_lock (adaptive) protects the interrupt state of the whole VM,
 * the queues and GICD_CTLR.  It is never held with DAIF masked: the flush and
 * the sync run on either side of the masked window.  Lock order is
 * vcpu->lock, then vg_lock; notification takes vcpu->lock after vg_lock is
 * dropped.  The LR shadow (vc_lr_*, hc_ich_*) and vc_lines belong to the vCPU
 * thread.  Region addresses and vg_attached change only under the VM write
 * lock, with every vCPU frozen.
 */

#include <sys/types.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysmacros.h>
#include <sys/errno.h>
#include <sys/kmem.h>
#include <sys/cpuvar.h>
#include <sys/time.h>
#include <sys/hypregs.h>
#include <asm/hypregs.h>

#include <sys/vmm.h>
#include <sys/vmm_dev.h>
#include <sys/vmm_kernel.h>

#include "vmm_hyp.h"
#include "vmm_vgic.h"

CTASSERT(VGIC_NIRQS <= VGIC_NWORDS * 64);

#define	VGIC_SETSPI_NSR		0x40

/* ICC_SGI1R_EL1 fields */
#define	SGI1R_TARGETS(v)	((v) & 0xffff)
#define	SGI1R_AFF1(v)		(((v) >> 16) & 0xff)
#define	SGI1R_INTID(v)		(((v) >> 24) & 0xf)
#define	SGI1R_AFF2(v)		(((v) >> 32) & 0xff)
#define	SGI1R_IRM		(1UL << 40)
#define	SGI1R_RS(v)		(((v) >> 44) & 0xf)
#define	SGI1R_AFF3(v)		(((v) >> 48) & 0xff)

/* How long a register read waits for other vCPUs to fold their LRs back */
#define	VGIC_SETTLE_NS		(NANOSEC / 1000)

bool
vgic_pending(const vgic_irq_t *irq)
{
	return ((irq->vi_flags & VI_LATCH) != 0 ||
	    (irq->vi_flags & (VI_EDGE | VI_LINE)) == VI_LINE);
}

bool
vgic_deliverable(const vgic_t *vg, const vgic_irq_t *irq)
{
	return ((vg->vg_ctlr & GICD_CTLR_ENGRP1) != 0 &&
	    (irq->vi_flags & VI_ENABLED) != 0 && vgic_pending(irq));
}

vgic_irq_t *
vgic_irq_lookup(vgic_t *vg, vgic_cpu_t *vc, uint_t intid)
{
	if (intid < VGIC_NPRIV)
		return (&vc->vc_priv[intid]);
	if (intid < VGIC_NIRQS)
		return (&vg->vg_spi[intid - VGIC_NPRIV]);
	return (NULL);
}

/* The vCPU that an affinity in GICD_IROUTER or an SGI target names. */
uint16_t
vgic_route(const vgic_t *vg, uint64_t aff)
{
	const int id = vmm_affinity_vcpu(aff, vg->vg_nframes);

	return (id < 0 ? VGIC_NOCPU : (uint16_t)id);
}

static void
vgic_queue_set(vgic_cpu_t *vc, uint_t intid, bool on)
{
	uint64_t *w = &vc->vc_queued[intid / 64];
	const uint64_t bit = 1UL << (intid % 64);

	if (on) {
		ASSERT0(*w & bit);
		*w |= bit;
		vc->vc_nqueued++;
	} else {
		ASSERT3U(*w & bit, !=, 0);
		VERIFY3U(vc->vc_nqueued, >, 0);
		*w &= ~bit;
		vc->vc_nqueued--;
	}
}

/*
 * After a change to an interrupt, put it in the queue it now belongs to, mark
 * that vCPU for a new flush, and add it to *notify if the change made the
 * interrupt deliverable (was says whether it already was).  An interrupt in a
 * list register stays where it is until its vCPU folds the LR back, which the
 * notification makes happen soon.
 */
void
vgic_irq_changed(vgic_t *vg, uint_t intid, vgic_irq_t *irq, bool was,
    vcpuset_t *notify)
{
	uint16_t want = VGIC_NOCPU;

	ASSERT(MUTEX_HELD(&vg->vg_lock));

	if ((irq->vi_flags & VI_INLR) != 0) {
		vg->vg_cpus[irq->vi_qcpu]->vc_dirty = 1;
		vcpuset_add(notify, irq->vi_qcpu);
		return;
	}
	if ((irq->vi_flags & VI_ACTIVE) != 0 && irq->vi_qcpu != VGIC_NOCPU) {
		want = irq->vi_qcpu;
	} else if ((vgic_pending(irq) || (irq->vi_flags & VI_ACTIVE) != 0) &&
	    irq->vi_target != VGIC_NOCPU &&
	    vg->vg_cpus[irq->vi_target] != NULL) {
		want = irq->vi_target;
	}
	if (want != irq->vi_qcpu) {
		if (irq->vi_qcpu != VGIC_NOCPU)
			vgic_queue_set(vg->vg_cpus[irq->vi_qcpu], intid, false);
		if (want != VGIC_NOCPU)
			vgic_queue_set(vg->vg_cpus[want], intid, true);
		irq->vi_qcpu = want;
	}
	if (want == VGIC_NOCPU)
		return;
	vg->vg_cpus[want]->vc_dirty = 1;
	if (!was && vgic_deliverable(vg, irq))
		vcpuset_add(notify, want);
}

void
vgic_set_latch(vgic_irq_t *irq, bool set)
{
	if (set) {
		irq->vi_flags |= VI_LATCH;
		if ((irq->vi_flags & VI_INLR) != 0) {
			irq->vi_flags |= VI_LATCH_NEW;
			irq->vi_flags &= ~VI_SYNC_CLRPEND;
		}
	} else {
		irq->vi_flags &= ~(VI_LATCH | VI_LATCH_NEW);
		if ((irq->vi_flags & VI_INLR) != 0)
			irq->vi_flags |= VI_SYNC_CLRPEND;
	}
}

void
vgic_set_active(vgic_irq_t *irq, bool set)
{
	if (set) {
		irq->vi_flags |= VI_ACTIVE;
		irq->vi_flags &= ~VI_SYNC_CLRACT;
		if ((irq->vi_flags & VI_INLR) != 0)
			irq->vi_flags |= VI_SYNC_SETACT;
	} else {
		irq->vi_flags &= ~(VI_ACTIVE | VI_SYNC_SETACT);
		if ((irq->vi_flags & VI_INLR) != 0)
			irq->vi_flags |= VI_SYNC_CLRACT;
	}
}

/* Every vCPU with queued interrupts flushes again. */
void
vgic_kick_all(vgic_t *vg, vcpuset_t *notify)
{
	ASSERT(MUTEX_HELD(&vg->vg_lock));

	for (uint_t i = 0; i < vg->vg_maxcpus; i++) {
		vgic_cpu_t *vc = vg->vg_cpus[i];

		if (vc != NULL && vc->vc_nqueued != 0) {
			vc->vc_dirty = 1;
			vcpuset_add(notify, i);
		}
	}
}

void
vgic_notify(vgic_t *vg, const vcpuset_t *notify)
{
	ASSERT(!MUTEX_HELD(&vg->vg_lock));

	for (int i = vcpuset_find(notify, 0); i != -1;
	    i = vcpuset_find(notify, i + 1)) {
		const vgic_cpu_t *vc = vg->vg_cpus[i];

		if (vc != NULL && vc->vc_vcpu != NULL)
			vcpu_notify_event(vc->vc_vcpu);
	}
}

/*
 * vCPUs other than the caller's that hold one of the 32 interrupts from first
 * (in vc's private range or the SPIs) in a list register.
 */
static bool
vgic_holders(vgic_t *vg, vgic_cpu_t *vc, uint_t first, vcpuset_t *holders)
{
	bool any = false;

	vcpuset_zero(holders);
	for (uint_t i = 0; i < 32; i++) {
		const vgic_irq_t *irq = vgic_irq_lookup(vg, vc, first + i);

		if (irq == NULL)
			break;
		if ((irq->vi_flags & VI_INLR) != 0) {
			vcpuset_add(holders, irq->vi_qcpu);
			any = true;
		}
	}
	return (any);
}

/*
 * Before a read of the pending or active bits of the 32 interrupts from
 * first, have the vCPUs that hold any of them in an LR fold the LRs back; see
 * the theory statement.  Called with vg_lock held, which it drops and takes
 * again.  Returns true if it raised vg_freeze, which the caller lowers once
 * it has read the state.
 */
bool
vgic_settle(vgic_t *vg, vgic_cpu_t *vc, uint_t first)
{
	vcpuset_t holders;
	hrtime_t deadline;

	ASSERT(MUTEX_HELD(&vg->vg_lock));

	if (!vgic_holders(vg, vc, first, &holders))
		return (false);

	vg->vg_freeze++;
	for (int i = vcpuset_find(&holders, 0); i != -1;
	    i = vcpuset_find(&holders, i + 1))
		vg->vg_cpus[i]->vc_dirty = 1;
	mutex_exit(&vg->vg_lock);
	vgic_notify(vg, &holders);

	/* While frozen, a holder that has synced stays clear of the LRs. */
	deadline = gethrtime() + VGIC_SETTLE_NS;
	for (int i = vcpuset_find(&holders, 0); i != -1; ) {
		if (!vg->vg_cpus[i]->vc_held) {
			i = vcpuset_find(&holders, i + 1);
			continue;
		}
		if (gethrtime() >= deadline)
			break;
		SMT_PAUSE();
	}
	mutex_enter(&vg->vg_lock);
	return (true);
}

static vgic_cpu_t *
vgic_cpu_alloc(vgic_t *vg, uint16_t id)
{
	vgic_cpu_t *vc, *cur;

	vc = kmem_zalloc(sizeof (*vc), KM_SLEEP);
	vc->vc_vgic = vg;
	vc->vc_id = id;
	vc->vc_sleep = true;
	for (uint_t i = 0; i < VGIC_NPRIV; i++) {
		vgic_irq_t *irq = &vc->vc_priv[i];

		irq->vi_target = id;
		irq->vi_qcpu = VGIC_NOCPU;
		if (i < VGIC_NSGI)
			irq->vi_flags = VI_ENABLED | VI_EDGE;
	}

	mutex_enter(&vg->vg_lock);
	if ((cur = vg->vg_cpus[id]) == NULL) {
		vg->vg_cpus[id] = vc;
		cur = vc;
		vc = NULL;
	}
	mutex_exit(&vg->vg_lock);
	if (vc != NULL)
		kmem_free(vc, sizeof (*vc));
	return (cur);
}

vgic_t *
vmm_vgic_create(uint16_t maxcpus)
{
	vgic_t *vg;

	VERIFY3U(maxcpus, >, 0);
	VERIFY3U(maxcpus, <=, VM_MAXCPU);

	vg = kmem_zalloc(sizeof (*vg), KM_SLEEP);
	mutex_init(&vg->vg_lock, NULL, MUTEX_DEFAULT, NULL);
	vg->vg_maxcpus = maxcpus;

	/* SPIs reset level-triggered, disabled and routed to vCPU 0. */
	for (uint_t i = 0; i < VGIC_NSPI; i++) {
		vg->vg_spi[i].vi_target = 0;
		vg->vg_spi[i].vi_qcpu = VGIC_NOCPU;
	}
	return (vg);
}

void
vmm_vgic_destroy(vgic_t *vg)
{
	for (uint_t i = 0; i < vg->vg_maxcpus; i++) {
		if (vg->vg_cpus[i] != NULL)
			kmem_free(vg->vg_cpus[i], sizeof (vgic_cpu_t));
	}
	mutex_destroy(&vg->vg_lock);
	kmem_free(vg, sizeof (*vg));
}

/* Bind a vCPU, when it is created, to its interrupt state. */
vgic_cpu_t *
vmm_vgic_cpu_create(vgic_t *vg, struct vcpu *vcpu, hypctx_t *hc, uint16_t id)
{
	vgic_cpu_t *vc;

	VERIFY3U(id, <, vg->vg_maxcpus);
	vc = vgic_cpu_alloc(vg, id);

	mutex_enter(&vg->vg_lock);
	vc->vc_hc = hc;
	vc->vc_vcpu = vcpu;
	mutex_exit(&vg->vg_lock);
	return (vc);
}

/*
 * The CPU interface as the architecture resets it: priority mask 0 and groups
 * disabled, with the smallest binary points the hardware has.
 */
void
vmm_vgic_cpu_reset(vgic_cpu_t *vc, hypctx_t *hc)
{
	hc->hc_ich_vmcr = 0;
	if (vgic_prebits != 0) {
		const uint64_t bpr0 = 7 - vgic_prebits;

		hc->hc_ich_vmcr = (bpr0 << ICH_VMCR_VBPR0_SHIFT) |
		    ((bpr0 + 1) << ICH_VMCR_VBPR1_SHIFT) | ICH_VMCR_VFIQEn;
	}
	hc->hc_vgic = vc;
}

void
vmm_vgic_cpu_destroy(vgic_cpu_t *vc)
{
	vgic_t *vg = vc->vc_vgic;

	mutex_enter(&vg->vg_lock);
	vc->vc_vcpu = NULL;
	vc->vc_hc = NULL;
	mutex_exit(&vg->vg_lock);
}

int
vmm_vgic_attach(vgic_t *vg, const struct vm_vgic_descr *d)
{
	const uint64_t ds = d->vgd_dist_start;
	const uint64_t rs = d->vgd_redist_start;
	const uint64_t rlen = d->vgd_redist_size;
	uint_t nframes;
	int err;

	if (d->vgd_version != VM_VGIC_V3)
		return (EINVAL);
	if ((err = vgic_host_setup()) != 0)
		return (err);
	if (vg->vg_attached)
		return (EEXIST);

	if (d->vgd_dist_size != VGIC_DIST_SIZE ||
	    !IS_P2ALIGNED(ds, VGIC_DIST_SIZE) ||
	    !IS_P2ALIGNED(rs, VGIC_RD_SIZE) || rlen == 0 ||
	    rlen % VGIC_FRAME_SIZE != 0 ||
	    rlen / VGIC_FRAME_SIZE > vg->vg_maxcpus)
		return (EINVAL);
	if (ds >= VMM_IPA_SIZE || VMM_IPA_SIZE - ds < VGIC_DIST_SIZE ||
	    rs >= VMM_IPA_SIZE || VMM_IPA_SIZE - rs < rlen)
		return (EINVAL);
	if (ds < rs + rlen && rs < ds + VGIC_DIST_SIZE)
		return (EINVAL);

	nframes = (uint_t)(rlen / VGIC_FRAME_SIZE);
	for (uint_t id = 0; id < nframes; id++)
		(void) vgic_cpu_alloc(vg, (uint16_t)id);

	mutex_enter(&vg->vg_lock);
	vg->vg_dist_base = ds;
	vg->vg_redist_base = rs;
	vg->vg_nframes = nframes;
	vg->vg_attached = true;
	mutex_exit(&vg->vg_lock);
	return (0);
}

/* Change the input of an SPI from userspace. */
int
vmm_vgic_line(vgic_t *vg, uint32_t intid, enum vm_irq_op op)
{
	vcpuset_t notify;
	vgic_irq_t *irq;
	bool was;

	if (!vg->vg_attached)
		return (ENXIO);
	if (intid < VGIC_NPRIV || intid >= VGIC_NIRQS)
		return (EINVAL);

	vcpuset_zero(&notify);
	mutex_enter(&vg->vg_lock);
	irq = &vg->vg_spi[intid - VGIC_NPRIV];
	was = vgic_deliverable(vg, irq);
	switch (op) {
	case VM_IRQ_ASSERT:
		if ((irq->vi_flags & VI_LINE) == 0) {
			irq->vi_flags |= VI_LINE;
			if ((irq->vi_flags & VI_EDGE) != 0)
				vgic_set_latch(irq, true);
		}
		break;
	case VM_IRQ_DEASSERT:
		irq->vi_flags &= ~VI_LINE;
		break;
	case VM_IRQ_PULSE:
		vgic_set_latch(irq, true);
		break;
	default:
		mutex_exit(&vg->vg_lock);
		return (EINVAL);
	}
	vgic_irq_changed(vg, intid, irq, was, &notify);
	mutex_exit(&vg->vg_lock);
	vgic_notify(vg, &notify);
	return (0);
}

/* An MSI: a write of an SPI number to GICD_SETSPI_NSR. */
int
vmm_vgic_msi(vgic_t *vg, uint64_t addr, uint64_t msg)
{
	if (!vg->vg_attached)
		return (ENXIO);
	if (addr != vg->vg_dist_base + VGIC_SETSPI_NSR || msg >= VGIC_NIRQS)
		return (EINVAL);
	return (vmm_vgic_line(vg, (uint32_t)msg, VM_IRQ_PULSE));
}

/* Apply the timer levels the vCPU thread sampled.  Its own vCPU; no notify. */
static void
vgic_apply_lines(vgic_t *vg, vgic_cpu_t *vc, uint_t lines)
{
	static const struct {
		uint_t	line;
		uint_t	intid;
	} map[] = {
		{ VT_LINE_VTIMER, VGIC_PPI_VTIMER },
		{ VT_LINE_PTIMER, VGIC_PPI_PTIMER },
	};
	vcpuset_t notify;

	ASSERT(MUTEX_HELD(&vg->vg_lock));
	vcpuset_zero(&notify);

	for (uint_t i = 0; i < ARRAY_SIZE(map); i++) {
		vgic_irq_t *irq = &vc->vc_priv[map[i].intid];
		const bool want = (lines & map[i].line) != 0;
		bool was;

		if (want == ((irq->vi_flags & VI_LINE) != 0))
			continue;
		was = vgic_deliverable(vg, irq);
		if (want)
			irq->vi_flags |= VI_LINE;
		else
			irq->vi_flags &= ~VI_LINE;
		vgic_irq_changed(vg, map[i].intid, irq, was, &notify);
	}
	vc->vc_lines = lines;
}

/* Keep the vgic_nlr smallest keys in best[], sorted. */
static void
vgic_best_insert(uint32_t *best, uint_t *nbestp, uint32_t key)
{
	uint_t n = *nbestp;
	uint_t i;

	if (n == vgic_nlr && key >= best[n - 1])
		return;
	if (n < vgic_nlr)
		n++;
	for (i = n - 1; i > 0 && best[i - 1] > key; i--)
		best[i] = best[i - 1];
	best[i] = key;
	*nbestp = n;
}

#define	KEY_PENDING	(1U << 24)
#define	KEY_PRIO_SHIFT	16
#define	KEY_INTID(k)	((k) & 0xffff)

/* Load the list registers for the next entry; lines are the timer levels. */
void
vmm_vgic_flush(vgic_cpu_t *vc, uint_t lines)
{
	vgic_t *vg = vc->vc_vgic;
	hypctx_t *hc = vc->vc_hc;
	uint32_t best[ICH_LR_MAX];
	uint_t nbest = 0, ncand = 0, nact = 0, npend = 0;
	uint64_t hcr = ICH_HCR_En;

	ASSERT0(hc->hc_ich_nlr);
	if (!vg->vg_attached) {
		hc->hc_ich_hcr = 0;
		return;
	}
	if (vc->vc_dirty == 0 && vc->vc_nqueued == 0 && lines == vc->vc_lines) {
		hc->hc_ich_hcr = hcr;
		return;
	}

	/* vmm_vgic_stale() holds the vCPU back until the thaw. */
	if (vg->vg_freeze != 0 && vc->vc_dirty != 0) {
		hc->hc_ich_hcr = hcr;
		return;
	}

	mutex_enter(&vg->vg_lock);
	if (lines != vc->vc_lines)
		vgic_apply_lines(vg, vc, lines);
	if (vg->vg_freeze != 0) {
		vc->vc_dirty = 1;
		hc->hc_ich_hcr = hcr;
		mutex_exit(&vg->vg_lock);
		return;
	}
	vc->vc_dirty = 0;

	for (uint_t w = 0; w < VGIC_NWORDS; w++) {
		uint64_t bits = vc->vc_queued[w];

		while (bits != 0) {
			const uint_t intid = w * 64 + lowbit(bits) - 1;
			const vgic_irq_t *irq = vgic_irq_lookup(vg, vc, intid);
			const bool act = (irq->vi_flags & VI_ACTIVE) != 0;

			bits &= bits - 1;
			if (!act && !vgic_deliverable(vg, irq))
				continue;
			ncand++;
			if (act)
				nact++;
			vgic_best_insert(best, &nbest, (act ? 0 : KEY_PENDING) |
			    ((uint32_t)irq->vi_prio << KEY_PRIO_SHIFT) | intid);
		}
	}

	vc->vc_lr_pend = 0;
	for (uint_t i = 0; i < nbest; i++) {
		const uint_t intid = KEY_INTID(best[i]);
		vgic_irq_t *irq = vgic_irq_lookup(vg, vc, intid);
		uint64_t lr = intid | ICH_LR_GROUP |
		    ((uint64_t)irq->vi_prio << ICH_LR_PRIORITY_SHIFT);

		if ((irq->vi_flags & VI_ACTIVE) != 0)
			lr |= ICH_LR_STATE_ACTIVE;
		if (vgic_deliverable(vg, irq)) {
			lr |= ICH_LR_STATE_PENDING;
			vc->vc_lr_pend |= 1U << i;
			npend++;
			if ((irq->vi_flags & VI_EDGE) != 0)
				irq->vi_flags &= ~VI_LATCH;
		}
		if ((irq->vi_flags & (VI_EDGE | VI_LINE)) == VI_LINE)
			lr |= ICH_LR_EOI;
		irq->vi_flags |= VI_INLR;
		hc->hc_ich_lr[i] = lr;
		vc->vc_lr_intid[i] = (uint16_t)intid;
	}
	hc->hc_ich_nlr = nbest;
	vc->vc_held = nbest != 0;

	if (ncand > nbest) {
		if (npend != 0)
			hcr |= ICH_HCR_NPIE;
		else if (vgic_nlr > 1)
			hcr |= ICH_HCR_UIE;
	}
	if (nact > nbest)
		hcr |= ICH_HCR_LRENPIE;
	hc->hc_ich_hcr = hcr;
	mutex_exit(&vg->vg_lock);
}

/* Called with DAIF masked: has the queue changed since the flush? */
bool
vmm_vgic_stale(const vgic_cpu_t *vc)
{
	return (vc->vc_vgic->vg_attached && vc->vc_dirty != 0);
}

/*
 * The guest deactivated an interrupt that was not in a list register.  It
 * deactivates the most recently activated first, which is the one with the
 * highest priority.
 */
static void
vgic_eoi_unlisted(vgic_t *vg, vgic_cpu_t *vc, vcpuset_t *notify)
{
	vgic_irq_t *found = NULL;
	uint32_t fkey = UINT32_MAX;

	for (uint_t w = 0; w < VGIC_NWORDS; w++) {
		uint64_t bits = vc->vc_queued[w];

		while (bits != 0) {
			const uint_t intid = w * 64 + lowbit(bits) - 1;
			vgic_irq_t *irq = vgic_irq_lookup(vg, vc, intid);
			uint32_t key;

			bits &= bits - 1;
			if ((irq->vi_flags & (VI_ACTIVE | VI_INLR)) !=
			    VI_ACTIVE)
				continue;
			key = ((uint32_t)irq->vi_prio << KEY_PRIO_SHIFT) |
			    intid;
			if (key < fkey) {
				fkey = key;
				found = irq;
			}
		}
	}
	if (found != NULL) {
		found->vi_flags &= ~VI_ACTIVE;
		vgic_irq_changed(vg, KEY_INTID(fkey), found, true, notify);
	}
}

/* Fold the list registers back after an exit, or after an aborted entry. */
void
vmm_vgic_sync(vgic_cpu_t *vc)
{
	vgic_t *vg = vc->vc_vgic;
	hypctx_t *hc = vc->vc_hc;
	uint_t neoi = (uint_t)((hc->hc_ich_hcr & ICH_HCR_EOICOUNT_MASK) >>
	    ICH_HCR_EOICOUNT_SHIFT);
	vcpuset_t notify;

	if (hc->hc_ich_nlr == 0 && neoi == 0)
		return;

	vcpuset_zero(&notify);
	mutex_enter(&vg->vg_lock);
	for (; neoi > 0; neoi--)
		vgic_eoi_unlisted(vg, vc, &notify);

	for (uint_t i = 0; i < hc->hc_ich_nlr; i++) {
		const uint64_t lr = hc->hc_ich_lr[i];
		const uint_t intid = vc->vc_lr_intid[i];
		vgic_irq_t *irq = vgic_irq_lookup(vg, vc, intid);
		uint16_t f;

		VERIFY(irq != NULL);
		f = irq->vi_flags;
		if ((lr & ICH_LR_STATE_ACTIVE) != 0)
			f |= VI_ACTIVE;
		else
			f &= ~VI_ACTIVE;
		if ((f & VI_EDGE) != 0) {
			if ((lr & ICH_LR_STATE_PENDING) != 0)
				f |= VI_LATCH;
		} else if ((vc->vc_lr_pend & (1U << i)) != 0 &&
		    (lr & ICH_LR_STATE_PENDING) == 0 &&
		    (f & VI_LATCH_NEW) == 0) {
			f &= ~VI_LATCH;
		}
		if ((f & VI_SYNC_CLRPEND) != 0)
			f &= ~VI_LATCH;
		if ((f & VI_SYNC_CLRACT) != 0)
			f &= ~VI_ACTIVE;
		if ((f & VI_SYNC_SETACT) != 0)
			f |= VI_ACTIVE;
		f &= ~(VI_INLR | VI_LATCH_NEW | VI_SYNC_CLRPEND |
		    VI_SYNC_CLRACT | VI_SYNC_SETACT);
		irq->vi_flags = f;
		vgic_irq_changed(vg, intid, irq, irq->vi_target == vc->vc_id,
		    &notify);
	}
	hc->hc_ich_nlr = 0;
	hc->hc_ich_hcr = 0;
	vc->vc_lr_pend = 0;
	vc->vc_held = false;
	mutex_exit(&vg->vg_lock);
	vgic_notify(vg, &notify);
}

/*
 * The guest's running priority, from the active priority registers, or 0x100
 * if nothing is active.
 */
static uint_t
vgic_running_prio(const hypctx_t *hc)
{
	for (uint_t r = 0; r < vgic_naprs; r++) {
		const uint64_t bits = (hc->hc_ich_ap0r[r] |
		    hc->hc_ich_ap1r[r]) & UINT32_MAX;

		if (bits != 0) {
			return ((r * 32 + lowbit(bits) - 1) <<
			    (8 - vgic_prebits));
		}
	}
	return (0x100);
}

/*
 * Called from WFI with the vCPU lock held: would an interrupt be signalled to
 * the guest now?  lines are the current timer levels.  The binary point is
 * ignored, so this may say yes when the guest cannot take the interrupt yet;
 * WFI may complete early anyway.
 */
bool
vmm_vgic_wake(vgic_cpu_t *vc, uint_t lines)
{
	vgic_t *vg = vc->vc_vgic;
	const hypctx_t *hc = vc->vc_hc;
	const uint64_t vmcr = hc->hc_ich_vmcr;
	const uint_t pmr = (uint_t)((vmcr & ICH_VMCR_VPMR_MASK) >>
	    ICH_VMCR_VPMR_SHIFT);
	const uint_t rpr = vgic_running_prio(hc);
	const uint8_t gmask = (uint8_t)(0xffU << (8 - vgic_prebits));
	bool wake = false;

	if (!vg->vg_attached || (vmcr & ICH_VMCR_VENG1) == 0)
		return (false);

	mutex_enter(&vg->vg_lock);
	if (lines != vc->vc_lines)
		vgic_apply_lines(vg, vc, lines);
	for (uint_t w = 0; w < VGIC_NWORDS && !wake; w++) {
		uint64_t bits = vc->vc_queued[w];

		while (bits != 0) {
			const uint_t intid = w * 64 + lowbit(bits) - 1;
			const vgic_irq_t *irq = vgic_irq_lookup(vg, vc, intid);

			bits &= bits - 1;
			if ((irq->vi_flags & VI_ACTIVE) == 0 &&
			    vgic_deliverable(vg, irq) && irq->vi_prio < pmr &&
			    (uint_t)(irq->vi_prio & gmask) < rpr) {
				wake = true;
				break;
			}
		}
	}
	mutex_exit(&vg->vg_lock);
	return (wake);
}

/*
 * A guest write to ICC_SGI1R_EL1.  Range selectors other than 0 address no
 * vCPU, as GICD_TYPER.RSS is clear, and neither do affinities of vCPUs
 * without a redistributor frame.
 */
void
vmm_vgic_sgi(vgic_cpu_t *vc, uint64_t val)
{
	vgic_t *vg = vc->vc_vgic;
	const uint_t intid = SGI1R_INTID(val);
	vcpuset_t targets, notify;

	if (!vg->vg_attached)
		return;

	vcpuset_zero(&targets);
	vcpuset_zero(&notify);
	if ((val & SGI1R_IRM) != 0) {
		for (uint_t i = 0; i < vg->vg_nframes; i++) {
			if (i != vc->vc_id)
				vcpuset_add(&targets, i);
		}
	} else if (SGI1R_RS(val) == 0 && SGI1R_AFF2(val) == 0 &&
	    SGI1R_AFF3(val) == 0) {
		const uint64_t aff1 = SGI1R_AFF1(val) << 8;

		for (uint_t b = 0; b < VMM_AFF0_CPUS; b++) {
			uint16_t id;

			if ((SGI1R_TARGETS(val) & (1U << b)) == 0)
				continue;
			id = vgic_route(vg, aff1 | b);
			if (id != VGIC_NOCPU)
				vcpuset_add(&targets, id);
		}
	}

	mutex_enter(&vg->vg_lock);
	for (int id = vcpuset_find(&targets, 0); id != -1;
	    id = vcpuset_find(&targets, id + 1)) {
		vgic_irq_t *irq = &vg->vg_cpus[id]->vc_priv[intid];
		bool was;

		/* Already latched: the target has been told. */
		if ((irq->vi_flags & VI_LATCH) != 0)
			continue;
		was = vgic_deliverable(vg, irq);
		vgic_set_latch(irq, true);
		vgic_irq_changed(vg, intid, irq, was, &notify);
	}
	mutex_exit(&vg->vg_lock);
	vgic_notify(vg, &notify);
}
