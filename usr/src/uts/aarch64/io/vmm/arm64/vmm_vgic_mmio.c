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
 * Distributor and redistributor registers of the virtual GICv3.  Accesses of
 * a size or alignment the architecture does not allow, and registers that are
 * not implemented, read as zero and ignore writes.
 */

#include <sys/types.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysmacros.h>
#include <sys/cpuvar.h>

#include "vmm_vgic.h"

#define	GICD_TYPER		0x0004
#define	GICD_IIDR		0x0008
#define	GICD_SETSPI_NSR		0x0040
#define	GICD_CLRSPI_NSR		0x0048
#define	GICD_IGROUPR		0x0080
#define	GICD_ISENABLER		0x0100
#define	GICD_ICENABLER		0x0180
#define	GICD_ISPENDR		0x0200
#define	GICD_ICPENDR		0x0280
#define	GICD_ISACTIVER		0x0300
#define	GICD_ICACTIVER		0x0380
#define	GICD_IPRIORITYR		0x0400
#define	GICD_IPRIORITYR_END	0x0800
#define	GICD_ICFGR		0x0c00
#define	GICD_ICFGR_END		0x0d00
#define	GICD_IROUTER		0x6000
#define	GICD_IROUTER_END	0x7fe0
#define	GIC_PIDR2		0xffe8

#define	GICR_CTLR		0x0000
#define	GICR_IIDR		0x0004
#define	GICR_TYPER		0x0008
#define	GICR_WAKER		0x0014
#define	GICR_SGI_BASE		VGIC_RD_SIZE

/* ITLinesNumber 31, IDbits 9, MBIS, No1N */
#define	VGIC_TYPER		(31U | (9U << 19) | (1U << 16) | (1U << 25))
/* Implementer: Arm */
#define	VGIC_IIDR		0x43bU
/* ArchRev GICv3 */
#define	VGIC_PIDR2		0x3bU

#define	GICR_TYPER_LAST		(1UL << 4)
#define	GICR_WAKER_SLEEP	0x2U
#define	GICR_WAKER_ASLEEP	0x4U

#define	SGI_ICFGR		0xaaaaaaaaU

#define	IROUTER_MASK		0xff00ffffffUL

typedef enum {
	VB_ENABLE,
	VB_PEND,
	VB_ACTIVE,
} vgic_bit_t;

/*
 * A register with one bit per interrupt, for the 32 INTIDs from first.  A
 * write sets (set) or clears the bits written as one.
 */
static uint32_t
vgic_bits(vgic_t *vg, vgic_cpu_t *vc, uint_t first, vgic_bit_t kind,
    bool write, bool set, uint32_t wval, vcpuset_t *notify)
{
	uint32_t rval = 0;
	bool frozen = false;

	if (!write && kind != VB_ENABLE)
		frozen = vgic_settle(vg, vc, first);

	for (uint_t i = 0; i < 32; i++) {
		const uint_t intid = first + i;
		vgic_irq_t *irq = vgic_irq_lookup(vg, vc, intid);
		bool was, on = false;

		if (irq == NULL)
			break;
		if (!write) {
			switch (kind) {
			case VB_ENABLE:
				on = (irq->vi_flags & VI_ENABLED) != 0;
				break;
			case VB_PEND:
				on = vgic_pending(irq);
				break;
			case VB_ACTIVE:
				on = (irq->vi_flags & VI_ACTIVE) != 0;
				break;
			}
			if (on)
				rval |= 1U << i;
			continue;
		}
		if ((wval & (1U << i)) == 0)
			continue;

		was = vgic_deliverable(vg, irq);
		switch (kind) {
		case VB_ENABLE:
			if (set)
				irq->vi_flags |= VI_ENABLED;
			else
				irq->vi_flags &= ~VI_ENABLED;
			break;
		case VB_PEND:
			vgic_set_latch(irq, set);
			break;
		case VB_ACTIVE:
			vgic_set_active(irq, set);
			break;
		}
		vgic_irq_changed(vg, intid, irq, was, notify);
	}
	if (frozen) {
		VERIFY3U(vg->vg_freeze, >, 0);
		vg->vg_freeze--;
	}
	return (rval);
}

/*
 * The set and clear register pairs (ISENABLER, ICENABLER, ...) that start at
 * off.  Returns false if off is not in one of them.
 */
static bool
vgic_bitregs(vgic_t *vg, vgic_cpu_t *vc, uint_t off, bool write,
    uint64_t *val, vcpuset_t *notify)
{
	static const struct {
		uint_t		base;
		vgic_bit_t	kind;
		bool		set;
	} regs[] = {
		{ GICD_ISENABLER, VB_ENABLE, true },
		{ GICD_ICENABLER, VB_ENABLE, false },
		{ GICD_ISPENDR, VB_PEND, true },
		{ GICD_ICPENDR, VB_PEND, false },
		{ GICD_ISACTIVER, VB_ACTIVE, true },
		{ GICD_ICACTIVER, VB_ACTIVE, false },
	};
	const uint_t reg = off & ~0x7fU;

	for (uint_t i = 0; i < ARRAY_SIZE(regs); i++) {
		if (regs[i].base != reg)
			continue;
		*val = vgic_bits(vg, vc, (off - reg) * 8, regs[i].kind, write,
		    regs[i].set, (uint32_t)*val, notify);
		return (true);
	}
	return (false);
}

/* IPRIORITYR bytes for INTIDs first to first + size - 1 */
static void
vgic_prio(vgic_t *vg, vgic_cpu_t *vc, uint_t first, uint_t size, bool write,
    uint64_t *val, vcpuset_t *notify)
{
	uint64_t rval = 0;

	for (uint_t i = 0; i < size; i++) {
		vgic_irq_t *irq = vgic_irq_lookup(vg, vc, first + i);

		if (irq == NULL)
			break;
		if (!write) {
			rval |= (uint64_t)irq->vi_prio << (i * 8);
			continue;
		}
		irq->vi_prio = (uint8_t)(*val >> (i * 8)) & vgic_primask;
		vgic_irq_changed(vg, first + i, irq, true, notify);
	}
	if (!write)
		*val = rval;
}

static void
vgic_dist_ctlr(vgic_t *vg, bool write, uint64_t *val, vcpuset_t *notify)
{
	uint32_t ctlr;

	if (!write) {
		*val = vg->vg_ctlr | GICD_CTLR_ARE | GICD_CTLR_DS;
		return;
	}
	ctlr = (uint32_t)*val & (GICD_CTLR_ENGRP0 | GICD_CTLR_ENGRP1);
	if (ctlr != vg->vg_ctlr) {
		vg->vg_ctlr = ctlr;
		vgic_kick_all(vg, notify);
	}
}

static void
vgic_irouter(vgic_t *vg, uint_t off, uint_t size, bool write, uint64_t *val,
    vcpuset_t *notify)
{
	const uint_t intid = (off - GICD_IROUTER) / 8;
	const uint_t shift = (off & 4) * 8;
	vgic_irq_t *irq;
	uint64_t r, mask;

	if (intid < VGIC_NPRIV || intid >= VGIC_NIRQS)
		return;
	irq = &vg->vg_spi[intid - VGIC_NPRIV];
	r = vg->vg_irouter[intid - VGIC_NPRIV];
	mask = (size == 8) ? UINT64_MAX : ((uint64_t)UINT32_MAX << shift);
	if (!write) {
		*val = (r & mask) >> shift;
		return;
	}
	r = ((r & ~mask) | ((*val << shift) & mask)) & IROUTER_MASK;
	vg->vg_irouter[intid - VGIC_NPRIV] = r;
	irq->vi_target = vgic_route(vg, r);
	vgic_irq_changed(vg, intid, irq, false, notify);
}

static void
vgic_setspi(vgic_t *vg, uint64_t v, bool set, vcpuset_t *notify)
{
	const uint_t intid = (uint_t)(v & 0x3ff);
	vgic_irq_t *irq;
	bool was;

	if (intid < VGIC_NPRIV || intid >= VGIC_NIRQS)
		return;
	irq = &vg->vg_spi[intid - VGIC_NPRIV];
	was = vgic_deliverable(vg, irq);
	vgic_set_latch(irq, set);
	vgic_irq_changed(vg, intid, irq, was, notify);
}

static void
vgic_dist(vgic_t *vg, vgic_cpu_t *vc, uint_t off, uint_t size, bool write,
    uint64_t *val, vcpuset_t *notify)
{
	if (off >= GICD_IROUTER && off < GICD_IROUTER_END &&
	    (size == 4 || (size == 8 && IS_P2ALIGNED(off, 8)))) {
		vgic_irouter(vg, off, size, write, val, notify);
		return;
	}
	if (off >= GICD_IPRIORITYR && off < GICD_IPRIORITYR_END &&
	    (size == 1 || size == 4)) {
		if (off - GICD_IPRIORITYR >= VGIC_NPRIV)
			vgic_prio(vg, vc, off - GICD_IPRIORITYR, size, write,
			    val, notify);
		return;
	}
	if (size != 4)
		return;

	if (off >= GICD_ISENABLER && off < GICD_IPRIORITYR) {
		/* With affinity routing, the redistributor has INTIDs 0-31. */
		if ((off & 0x7f) != 0)
			(void) vgic_bitregs(vg, vc, off, write, val, notify);
		return;
	}
	if (off >= GICD_IGROUPR && off < GICD_IGROUPR + 0x80) {
		if (!write && off != GICD_IGROUPR)
			*val = UINT32_MAX;
		return;
	}
	if (off >= GICD_ICFGR + 8 && off < GICD_ICFGR_END) {
		const uint_t first = (off - GICD_ICFGR) * 4;
		uint32_t r = 0;

		for (uint_t i = 0; i < 16 && first + i < VGIC_NIRQS; i++) {
			vgic_irq_t *irq = &vg->vg_spi[first + i - VGIC_NPRIV];
			const uint32_t bit = 2U << (i * 2);
			bool was;

			if (!write) {
				if ((irq->vi_flags & VI_EDGE) != 0)
					r |= bit;
				continue;
			}
			was = vgic_deliverable(vg, irq);
			if ((*val & bit) != 0)
				irq->vi_flags |= VI_EDGE;
			else
				irq->vi_flags &= ~VI_EDGE;
			vgic_irq_changed(vg, first + i, irq, was, notify);
		}
		if (!write)
			*val = r;
		return;
	}

	switch (off) {
	case 0:
		vgic_dist_ctlr(vg, write, val, notify);
		break;
	case GICD_TYPER:
		if (!write)
			*val = VGIC_TYPER;
		break;
	case GICD_IIDR:
		if (!write)
			*val = VGIC_IIDR;
		break;
	case GICD_SETSPI_NSR:
	case GICD_CLRSPI_NSR:
		if (write)
			vgic_setspi(vg, *val, off == GICD_SETSPI_NSR, notify);
		break;
	case GIC_PIDR2:
		if (!write)
			*val = VGIC_PIDR2;
		break;
	default:
		break;
	}
}

/* The RD_base and SGI_base frames of redistributor rd. */
static void
vgic_redist(vgic_t *vg, uint_t rd, uint_t off, uint_t size, bool write,
    uint64_t *val, vcpuset_t *notify)
{
	vgic_cpu_t *vc = vg->vg_cpus[rd];
	uint64_t typer;

	if (off == GICR_TYPER || off == GICR_TYPER + 4) {
		if (write || (size == 8 && off != GICR_TYPER) ||
		    (size != 4 && size != 8))
			return;
		typer = ((uint64_t)(rd >> 4) << 40) |
		    ((uint64_t)(rd & 0xf) << 32) | ((uint64_t)rd << 8);
		if (rd == vg->vg_nframes - 1)
			typer |= GICR_TYPER_LAST;
		*val = (size == 8) ? typer : (typer >> ((off & 4) * 8)) &
		    UINT32_MAX;
		return;
	}
	if (off >= GICR_SGI_BASE + GICD_IPRIORITYR &&
	    off < GICR_SGI_BASE + GICD_IPRIORITYR + VGIC_NPRIV &&
	    (size == 1 || size == 4)) {
		vgic_prio(vg, vc, off - GICR_SGI_BASE - GICD_IPRIORITYR, size,
		    write, val, notify);
		return;
	}
	if (size != 4)
		return;
	if (off >= GICR_SGI_BASE && (off & 0x7f) == 0 &&
	    vgic_bitregs(vg, vc, off - GICR_SGI_BASE, write, val, notify))
		return;

	switch (off) {
	case GICR_IIDR:
		if (!write)
			*val = VGIC_IIDR;
		break;
	case GICR_WAKER:
		if (write) {
			vc->vc_sleep = (*val & GICR_WAKER_SLEEP) != 0;
		} else if (vc->vc_sleep) {
			*val = GICR_WAKER_SLEEP | GICR_WAKER_ASLEEP;
		}
		break;
	case GIC_PIDR2:
		if (!write)
			*val = VGIC_PIDR2;
		break;
	case GICR_SGI_BASE + GICD_IGROUPR:
		if (!write)
			*val = UINT32_MAX;
		break;
	case GICR_SGI_BASE + GICD_ICFGR:
		if (!write)
			*val = SGI_ICFGR;
		break;
	default:
		break;
	}
}

/*
 * A guest access to gpa that has a valid syndrome.  Returns false if gpa is
 * not in a vGIC region.  *val is the value written, or receives the value
 * read, zero extended.
 */
bool
vmm_vgic_mmio(vgic_cpu_t *vc, uint64_t gpa, uint_t size, bool write,
    uint64_t *val)
{
	vgic_t *vg = vc->vc_vgic;
	vcpuset_t notify;
	uint64_t wval = 0;
	bool dist;

	if (!vg->vg_attached)
		return (false);
	if (gpa - vg->vg_dist_base < VGIC_DIST_SIZE) {
		dist = true;
	} else if (gpa - vg->vg_redist_base <
	    (uint64_t)vg->vg_nframes * VGIC_FRAME_SIZE) {
		dist = false;
	} else {
		return (false);
	}

	if (write) {
		wval = *val;
		if (size < 8)
			wval &= (1UL << (size * 8)) - 1;
	}
	*val = 0;
	if (!IS_P2ALIGNED(gpa, size))
		return (true);

	vcpuset_zero(&notify);
	mutex_enter(&vg->vg_lock);
	if (dist) {
		vgic_dist(vg, vc, (uint_t)(gpa - vg->vg_dist_base), size,
		    write, write ? &wval : val, &notify);
	} else {
		const uint64_t off = gpa - vg->vg_redist_base;

		vgic_redist(vg, (uint_t)(off / VGIC_FRAME_SIZE),
		    (uint_t)(off % VGIC_FRAME_SIZE), size, write,
		    write ? &wval : val, &notify);
	}
	mutex_exit(&vg->vg_lock);
	vgic_notify(vg, &notify);
	return (true);
}
