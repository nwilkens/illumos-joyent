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

#ifndef _VMM_VGIC_H
#define	_VMM_VGIC_H

/*
 * Virtual GICv3: shared by vmm_vgic.c (interrupt state, list registers,
 * injection) and vmm_vgic_mmio.c (distributor and redistributor registers).
 * See the theory statement in vmm_vgic.c.
 */

#include <sys/types.h>
#include <sys/stdbool.h>
#include <sys/ksynch.h>
#include <sys/hypregs.h>
#include <sys/vmm.h>
#include <sys/vmm_kernel.h>
#include <sys/vmm_vcpuset.h>

#include "vmm_hyp.h"

#ifdef __cplusplus
extern "C" {
#endif

struct vcpu;
struct vm_vgic_descr;

#define	VGIC_NSGI		16
#define	VGIC_NPRIV		32
/* INTIDs 1020-1023 are special; everything below is implemented. */
#define	VGIC_NIRQS		1020
#define	VGIC_NSPI		(VGIC_NIRQS - VGIC_NPRIV)
#define	VGIC_NWORDS		(1024 / 64)

#define	VGIC_PPI_VTIMER		27
#define	VGIC_PPI_PTIMER		30

/* vCPU number for "no vCPU" in vi_qcpu and vi_target */
#define	VGIC_NOCPU		0xffff

/* Region sizes */
#define	VGIC_DIST_SIZE		0x10000
#define	VGIC_RD_SIZE		0x10000
#define	VGIC_FRAME_SIZE		(2 * VGIC_RD_SIZE)

/* GICD_CTLR as the guest sees it: one security state, affinity routing */
#define	GICD_CTLR_ENGRP0	0x01U
#define	GICD_CTLR_ENGRP1	0x02U
#define	GICD_CTLR_ARE		0x10U
#define	GICD_CTLR_DS		0x40U

/* Values of vi_flags */
#define	VI_ENABLED		0x0001
#define	VI_LATCH		0x0002	/* pending latch */
#define	VI_LINE			0x0004	/* input level */
#define	VI_ACTIVE		0x0008
#define	VI_EDGE			0x0010	/* edge-triggered */
#define	VI_INLR			0x0020	/* in a list register of vi_qcpu */
#define	VI_LATCH_NEW		0x0040	/* latch set while VI_INLR */
#define	VI_SYNC_CLRPEND		0x0080	/* pending cleared while VI_INLR */
#define	VI_SYNC_CLRACT		0x0100	/* active cleared while VI_INLR */
#define	VI_SYNC_SETACT		0x0200	/* active set while VI_INLR */

typedef struct vgic_irq {
	uint8_t		vi_prio;
	uint8_t		vi_pad;
	uint16_t	vi_flags;
	uint16_t	vi_target;	/* vCPU the interrupt is routed to */
	uint16_t	vi_qcpu;	/* vCPU whose queue holds it */
} vgic_irq_t;

typedef struct vgic vgic_t;

typedef struct vgic_cpu {
	vgic_t		*vc_vgic;
	struct vcpu	*vc_vcpu;
	hypctx_t	*vc_hc;
	uint16_t	vc_id;
	bool		vc_sleep;	/* GICR_WAKER.ProcessorSleep */
	volatile uint_t	vc_dirty;	/* queue changed since the flush */
	volatile bool	vc_held;	/* LRs loaded and not yet synced */
	uint_t		vc_nqueued;
	uint_t		vc_lines;	/* timer lines last applied */
	uint16_t	vc_lr_pend;	/* LRs loaded in the pending state */
	uint16_t	vc_lr_intid[ICH_LR_MAX];
	uint64_t	vc_queued[VGIC_NWORDS];
	vgic_irq_t	vc_priv[VGIC_NPRIV];
} vgic_cpu_t;

struct vgic {
	kmutex_t	vg_lock;
	bool		vg_attached;
	uint16_t	vg_maxcpus;
	uint_t		vg_nframes;
	volatile uint_t	vg_freeze;	/* see vgic_settle() */
	uint32_t	vg_ctlr;
	uint64_t	vg_dist_base;
	uint64_t	vg_redist_base;
	vgic_cpu_t	*vg_cpus[VM_MAXCPU];
	uint64_t	vg_irouter[VGIC_NSPI];
	vgic_irq_t	vg_spi[VGIC_NSPI];
};

/* Hardware properties, set by vmm_vgic_init() */
extern uint_t vgic_nlr;
extern uint8_t vgic_primask;
extern uint_t vgic_prebits;
extern uint_t vgic_naprs;

/* vmm_vgic_host.c */
extern int vmm_vgic_init(void);
extern void vmm_vgic_fini(void);
extern int vgic_host_setup(void);

/* vmm_vgic.c */
extern vgic_t *vmm_vgic_create(uint16_t);
extern void vmm_vgic_destroy(vgic_t *);
extern vgic_cpu_t *vmm_vgic_cpu_create(vgic_t *, struct vcpu *, hypctx_t *,
    uint16_t);
extern void vmm_vgic_cpu_reset(vgic_cpu_t *, hypctx_t *);
extern void vmm_vgic_cpu_destroy(vgic_cpu_t *);
extern int vmm_vgic_attach(vgic_t *, const struct vm_vgic_descr *);
extern int vmm_vgic_line(vgic_t *, uint32_t, enum vm_irq_op);
extern int vmm_vgic_msi(vgic_t *, uint64_t, uint64_t);
extern void vmm_vgic_flush(vgic_cpu_t *, uint_t);
extern bool vmm_vgic_stale(const vgic_cpu_t *);
extern void vmm_vgic_sync(vgic_cpu_t *);
extern bool vmm_vgic_wake(vgic_cpu_t *, uint_t);
extern void vmm_vgic_sgi(vgic_cpu_t *, uint64_t);

/* Shared by vmm_vgic.c and vmm_vgic_mmio.c; vg_lock held */
extern vgic_irq_t *vgic_irq_lookup(vgic_t *, vgic_cpu_t *, uint_t);
extern bool vgic_pending(const vgic_irq_t *);
extern bool vgic_deliverable(const vgic_t *, const vgic_irq_t *);
extern void vgic_irq_changed(vgic_t *, uint_t, vgic_irq_t *, bool,
    vcpuset_t *);
extern void vgic_set_latch(vgic_irq_t *, bool);
extern void vgic_set_active(vgic_irq_t *, bool);
extern void vgic_kick_all(vgic_t *, vcpuset_t *);
extern uint16_t vgic_route(const vgic_t *, uint64_t);
extern bool vgic_settle(vgic_t *, vgic_cpu_t *, uint_t);
/* vg_lock not held */
extern void vgic_notify(vgic_t *, const vcpuset_t *);

/* vmm_vgic_mmio.c */
extern bool vmm_vgic_mmio(vgic_cpu_t *, uint64_t, uint_t, bool, uint64_t *);

#ifdef __cplusplus
}
#endif

#endif /* _VMM_VGIC_H */
