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
 * DMA through the SMMU: the hooks that rootnex calls.
 *
 * rootnex probes a device when a DMA handle is allocated for it.  The
 * answer is one of three.  The device is translated: its stream is attached
 * to a domain, each bind maps the buffer at one run of I/O addresses in
 * that domain, which rootnex cuts into cookies, and each unbind unmaps it
 * and waits for the SMMU, and a device with ATS on, to forget it.  Or its
 * DMA is not translated, and nothing here is involved again.  Or the
 * handle is refused: the function is named in smmu_stage1 and for whatever
 * reason is not translated, or its stream has been stopped.  A function
 * that is named in smmu_stage1 never gets a physical address in a cookie.
 *
 * If an unmap fails, the SMMU or the device may still hold a translation
 * for memory that is about to be reused.  The stream is stopped for good,
 * the mapping stays on the domain's books, and rootnex is told, so that the
 * handle stays bound.  None of this pins the memory: a driver that frees
 * it regardless is not prevented.
 *
 * The probe can run in interrupt context, so it uses only property lookups
 * that do not allocate.
 *
 * What a translated device can still reach:
 *
 * - With smmu_ats, anything.  The device marks transactions as translated
 *   and the SMMU passes them without looking at the domain, so ATS is for
 *   devices that are trusted.
 * - The whole of the first and last page of a buffer that does not begin
 *   and end on page boundaries, and so whatever else is in those pages.
 * - For reading, a buffer bound with DDI_DMA_READ alone: stage 1 has no
 *   permission that allows writes and not reads.
 * - The reserved memory ranges that the IORT gives for its stream, and the
 *   whole MSI doorbell frame of its ITS, with which it can raise the
 *   interrupts of other devices of that ITS.
 */

#include <sys/types.h>
#include <sys/cmn_err.h>
#include <sys/ddi.h>
#include <sys/pci.h>
#include <sys/rootnex.h>
#include <sys/smmu_impl.h>
#include <sys/sunddi.h>
#include <sys/sysmacros.h>

/* Bound on the walk from a node up to its PCI function. */
#define	SMMU_DMA_MAXDEPTH	16

/* Refused handle allocations are logged at most this often, in seconds. */
#define	SMMU_DMA_LOG_INTERVAL	10

static volatile clock_t smmu_dma_logged;

static void
smmu_dma_denied(dev_info_t *rdip, const char *why)
{
	clock_t now = ddi_get_lbolt();
	clock_t last = smmu_dma_logged;

	if (last != 0 &&
	    now - last < drv_usectohz(SMMU_DMA_LOG_INTERVAL * MICROSEC)) {
		return;
	}
	smmu_dma_logged = now;

	dev_err(rdip, CE_WARN, "smmu: DMA handle refused: %s", why);
}

/* Room for the "reg" property of a function with many address ranges. */
#define	SMMU_DMA_REGINTS	(5 * 32)

/*
 * Whether a node is a PCI function: 1 with its segment and requester ID,
 * 0 if it is not one, -1 if it is one that cannot be identified.  A PCI
 * function has a vendor-id and inherits pci-segment from its root complex.
 */
static int
smmu_dma_pci_func(dev_info_t *dip, uint32_t *segp, uint16_t *ridp)
{
	int reg[SMMU_DMA_REGINTS], len = sizeof (reg), seg;

	if (ddi_prop_get_int(DDI_DEV_T_ANY, dip, DDI_PROP_DONTPASS,
	    "vendor-id", -1) == -1) {
		return (0);
	}

	if ((seg = ddi_prop_get_int(DDI_DEV_T_ANY, dip, 0, "pci-segment",
	    -1)) < 0 ||
	    ddi_prop_op(DDI_DEV_T_ANY, dip, PROP_LEN_AND_VAL_BUF,
	    DDI_PROP_DONTPASS, "reg", (caddr_t)reg, &len) !=
	    DDI_PROP_SUCCESS ||
	    len < sizeof (reg[0])) {
		return (-1);
	}

	*segp = seg;
	*ridp = PCI_REG_BDFR_G(reg[0]) >> 8;
	return (1);
}

/*
 * DMA handles are also allocated on behalf of children of a PCI function,
 * such as the blkdev node of a disk controller, so the function is looked
 * for among the node's ancestors.
 */
static int
smmu_dma_probe(dev_info_t *rdip, void **ctxp)
{
	dev_info_t *dip = rdip;
	smmu_attach_t *sa;
	boolean_t selected;
	uint32_t seg, sid;
	uint16_t rid;
	smmu_t *sc;

	*ctxp = NULL;

	/* Nothing below a root complex: not a PCI device. */
	if (ddi_prop_get_int(DDI_DEV_T_ANY, rdip, 0, "pci-segment", -1) < 0)
		return (0);

	for (uint_t depth = 0; ; depth++) {
		int func = smmu_dma_pci_func(dip, &seg, &rid);

		if (func == 1)
			break;
		if (func == 0 && ddi_prop_get_int(DDI_DEV_T_ANY, dip,
		    DDI_PROP_DONTPASS, "pci-segment", -1) >= 0) {
			/* The root complex itself. */
			return (0);
		}
		if (func == -1 || depth == SMMU_DMA_MAXDEPTH ||
		    (dip = ddi_get_parent(dip)) == NULL) {
			smmu_dma_denied(rdip, "its PCI function could not "
			    "be identified");
			return (EIO);
		}
	}

	selected = smmu_dev_selected(seg, rid);

	switch (smmu_pci_lookup(seg, rid >> 8, (rid >> 3) & 0x1f, rid & 0x7,
	    &sc, &sid)) {
	case 0:
		break;
	case ENOENT:
		if (selected) {
			smmu_dma_denied(rdip, "it is named in smmu_stage1 "
			    "but the IORT routes it to no SMMU");
			return (EIO);
		}
		return (0);
	default:
		if (selected) {
			smmu_dma_denied(rdip, "it is named in smmu_stage1 "
			    "but its SMMU has not attached");
			return (EAGAIN);
		}
		return (0);
	}

	if ((sa = smmu_stream_attached(sc, sid)) == NULL) {
		if (selected) {
			smmu_dma_denied(rdip, "it is named in smmu_stage1 "
			    "but its SMMU is not enabled");
			return (EIO);
		}
		return (0);
	}

	if (sa->sa_quarantined || sa->sa_dom == NULL) {
		smmu_dma_denied(rdip, "its stream has been stopped");
		return (EIO);
	}

	*ctxp = sa;
	return (0);
}

/*
 * Whether the DMA of a device is translated: the addresses in its DMA
 * cookies are then I/O addresses, not physical ones.
 */
boolean_t
smmu_dip_translated(dev_info_t *dip)
{
	void *ctx;

	return (smmu_dma_probe(dip, &ctx) == 0 && ctx != NULL);
}

static int
smmu_dma_map(void *ctx, const ddi_dma_cookie_t *cookies, uint_t ncookies,
    const ddi_dma_attr_t *attr, uint_t flags, boolean_t sleep,
    uint64_t *iovap)
{
	smmu_attach_t *sa = ctx;
	smmu_iova_req_t req = {
		.sir_align = attr->dma_attr_align,
		.sir_minaddr = attr->dma_attr_addr_lo,
		.sir_maxaddr = attr->dma_attr_addr_hi
	};
	smmu_prot_t prot = sleep ? 0 : SMMU_PROT_NOSLEEP;
	int err;

	if (sa->sa_quarantined)
		return (EIO);

	/* DDI_DMA_READ is a transfer from the device into memory. */
	if (flags & DDI_DMA_READ)
		prot |= SMMU_PROT_WRITE;
	if (flags & DDI_DMA_WRITE)
		prot |= SMMU_PROT_READ;
	if (!(flags & DDI_DMA_RDWR))
		prot |= SMMU_PROT_READ | SMMU_PROT_WRITE;

	err = smmu_dom_map_cookies(sa->sa_dom, cookies, ncookies, 0, prot,
	    &req, iovap);

	/* The rollback of a failed mapping could not be completed. */
	if (err == EIO)
		smmu_stream_quarantine(sa);

	return (err);
}

static int
smmu_dma_unmap(void *ctx, uint64_t iova, uint64_t len, boolean_t sleep)
{
	smmu_attach_t *sa = ctx;
	int err;

	if ((err = smmu_dom_unmap(sa->sa_dom, iova, len, sleep)) != 0 &&
	    err != EINVAL) {
		smmu_stream_quarantine(sa);
	}

	return (err);
}

static const rootnex_iommu_ops_t smmu_dma_ops = {
	.rio_probe = smmu_dma_probe,
	.rio_map = smmu_dma_map,
	.rio_unmap = smmu_dma_unmap
};

void
smmu_dma_init(void)
{
	rootnex_iommu_ops = &smmu_dma_ops;
}
