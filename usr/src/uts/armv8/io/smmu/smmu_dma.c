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
 * DMA through the SMMU: the hooks that rootnex calls for a device whose
 * stream is attached to a translation domain.
 *
 * A device is translated if its stream was put behind stage 1 when its SMMU
 * was enabled (smmu_stage1, see smmu_dev.c).  A DMA handle learns that when
 * it is allocated, so the device's driver has to attach after the SMMU has.
 * Each bind maps the buffer at one run of I/O addresses in the device's
 * domain, which rootnex cuts into cookies, and each unbind unmaps it and waits for the SMMU, and a device
 * with ATS on, to forget it.  If that fails the stream is made to abort,
 * because the memory is about to be reused.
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

/*
 * DMA handles are also allocated on behalf of children of a PCI function,
 * such as the blkdev node of a disk controller, so the function is looked
 * for among the node's ancestors.  A PCI function has a vendor-id and
 * inherits pci-segment from its root complex.
 */
static void *
smmu_dma_probe(dev_info_t *rdip)
{
	dev_info_t *dip = rdip;
	uint_t nreg;
	int *reg, seg, phys_hi;
	uint32_t sid;
	smmu_t *sc;

	if ((seg = ddi_prop_get_int(DDI_DEV_T_ANY, rdip, 0, "pci-segment",
	    -1)) < 0) {
		return (NULL);
	}

	for (uint_t depth = 0; ddi_prop_get_int(DDI_DEV_T_ANY, dip,
	    DDI_PROP_DONTPASS, "vendor-id", -1) == -1; depth++) {
		if (depth == SMMU_DMA_MAXDEPTH ||
		    (dip = ddi_get_parent(dip)) == NULL) {
			return (NULL);
		}
	}

	if (ddi_prop_lookup_int_array(DDI_DEV_T_ANY, dip, DDI_PROP_DONTPASS,
	    "reg", &reg, &nreg) != DDI_PROP_SUCCESS) {
		return (NULL);
	}
	phys_hi = (nreg >= 1) ? reg[0] : -1;
	ddi_prop_free(reg);

	if (nreg < 1 || smmu_pci_lookup(seg, PCI_REG_BUS_G(phys_hi),
	    PCI_REG_DEV_G(phys_hi), PCI_REG_FUNC_G(phys_hi), &sc,
	    &sid) != 0) {
		return (NULL);
	}

	return (smmu_stream_attached(sc, sid));
}

/*
 * Whether the DMA of a device is translated: the addresses in its DMA
 * cookies are then I/O addresses, not physical ones.
 */
boolean_t
smmu_dip_translated(dev_info_t *dip)
{
	return (smmu_dma_probe(dip) != NULL);
}

static int
smmu_dma_map(void *ctx, const ddi_dma_cookie_t *cookies, uint_t ncookies,
    uint64_t cpu_off, const ddi_dma_attr_t *attr, uint_t flags,
    boolean_t sleep, uint64_t *iovap)
{
	smmu_attach_t *sa = ctx;
	smmu_iova_req_t req = {
		.sir_align = attr->dma_attr_align,
		.sir_minaddr = attr->dma_attr_addr_lo,
		.sir_maxaddr = attr->dma_attr_addr_hi
	};
	smmu_prot_t prot = sleep ? 0 : SMMU_PROT_NOSLEEP;

	/* DDI_DMA_READ is a transfer from the device into memory. */
	if (flags & DDI_DMA_READ)
		prot |= SMMU_PROT_WRITE;
	if (flags & DDI_DMA_WRITE)
		prot |= SMMU_PROT_READ;
	if (!(flags & DDI_DMA_RDWR))
		prot |= SMMU_PROT_READ | SMMU_PROT_WRITE;

	return (smmu_dom_map_cookies(sa->sa_dom, cookies, ncookies, cpu_off,
	    prot, &req, iovap));
}

static void
smmu_dma_unmap(void *ctx, uint64_t iova, uint64_t len)
{
	smmu_attach_t *sa = ctx;
	smmu_t *sc = sa->sa_dom->sd_sc;
	uint32_t sid = sa->sa_sid;
	int err;

	if ((err = smmu_dom_unmap(sa->sa_dom, iova, len, B_FALSE)) == 0)
		return;

	dev_err(sc->smmu_dip, CE_WARN, "stream 0x%x: unmap of 0x%" PRIx64
	    " failed: error %d; stopping the stream", sid, iova, err);
	(void) smmu_stream_detach(sc, sid, SMMU_STREAM_ABORT);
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
