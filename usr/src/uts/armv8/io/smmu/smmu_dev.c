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
 * Streams that are put behind stage 1 translation when their SMMU is
 * enabled.
 *
 * smmu_stage1 (boot property, default absent) is a comma separated list of
 * PCI functions as segment/bus/device/function in hexadecimal, for example
 * "set smmu_stage1=f/1/0/0".  Each one gets a translation domain of its own
 * in which the reserved memory ranges that the IORT gives for its stream and
 * the MSI doorbell of every ITS are mapped 1:1, and nothing else is mapped.
 * A list that is not exactly of that form selects nothing.
 *
 * smmu_ats (boot property, default absent).  When "1", ATS is turned on for
 * each of those functions that has the capability, where the SMMU and the
 * root complex support it: the SMMU answers the device's translation
 * requests from the domain and the device may send translated transactions.
 *
 * smmu_identity_unsafe (boot property, default absent) is a temporary aid
 * for bringing up a device whose driver still hands it physical addresses.
 * When "1", all installed memory is also mapped 1:1 in each of those
 * domains, which gives the device the access it has in bypass.
 */

#include <sys/types.h>
#include <sys/cmn_err.h>
#include <sys/ddi.h>
#include <sys/ddi_impldefs.h>
#include <sys/ddi_implfuncs.h>
#include <sys/gic_reg.h>
#include <sys/memlist.h>
#include <sys/pci.h>
#include <sys/pci_cfgacc.h>
#include <sys/pcie.h>
#include <sys/smmu_impl.h>
#include <sys/sunddi.h>
#include <sys/sunndi.h>
#include <sys/sysmacros.h>
#include <vm/page.h>

/* I/O addresses handed out to a translated stream. */
#define	SMMU_DEV_IOVA_BASE	0x10000000ULL
#define	SMMU_DEV_IOVA_END	0xa0000000ULL

/* The 64KB frame of an ITS that holds GITS_TRANSLATER. */
#define	SMMU_ITS_FRAME		0x10000ULL

/* Bound on the walk of a device's extended capabilities. */
#define	SMMU_DEV_MAXCAPS	64

typedef struct smmu_dev_rc {
	uint32_t		sdr_segment;
	dev_info_t		*sdr_dip;
} smmu_dev_rc_t;

typedef struct smmu_dev_walk {
	smmu_domain_t		*sdw_dom;
	uint_t			sdw_ndoorbells;
	int			sdw_err;
} smmu_dev_walk_t;

/*
 * The ITS nodes are children of the interrupt controller, whose addresses
 * are those of the root (it has an empty "ranges").
 */
static int
smmu_dev_doorbell(dev_info_t *dip, void *arg)
{
	smmu_dev_walk_t *w = arg;
	const char *name = ddi_driver_name(dip);
	uint64_t base;
	uint_t ncells;
	int *cells, acells, err;

	if (name == NULL || strcmp(name, "gicv3_its") != 0)
		return (DDI_WALK_CONTINUE);

	acells = ddi_prop_get_int(DDI_DEV_T_ANY, ddi_get_parent(dip),
	    DDI_PROP_DONTPASS, "#address-cells", 2);
	if (ddi_prop_lookup_int_array(DDI_DEV_T_ANY, dip, DDI_PROP_DONTPASS,
	    "reg", &cells, &ncells) != DDI_PROP_SUCCESS) {
		return (DDI_WALK_CONTINUE);
	}

	if (acells == 2 && ncells >= 2) {
		base = (uint64_t)(uint32_t)cells[0] << 32 | (uint32_t)cells[1];
	} else if (acells == 1 && ncells >= 1) {
		base = (uint32_t)cells[0];
	} else {
		ddi_prop_free(cells);
		return (DDI_WALK_CONTINUE);
	}
	ddi_prop_free(cells);

	err = smmu_dom_map_identity(w->sdw_dom,
	    P2ALIGN(base + GITS_TRANSLATER, SMMU_ITS_FRAME),
	    SMMU_ITS_FRAME, SMMU_PROT_WRITE | SMMU_PROT_DEVICE);
	if (err != 0 && w->sdw_err == 0)
		w->sdw_err = err;
	if (err == 0)
		w->sdw_ndoorbells++;

	return (DDI_WALK_CONTINUE);
}

static boolean_t
smmu_dev_prop_set(const char *name)
{
	boolean_t set = B_FALSE;
	char *val;

	if (ddi_prop_lookup_string(DDI_DEV_T_ANY, ddi_root_node(),
	    DDI_PROP_DONTPASS, (char *)name, &val) == DDI_PROP_SUCCESS) {
		set = (strcmp(val, "1") == 0);
		ddi_prop_free(val);
	}

	return (set);
}

static int
smmu_dev_find_rc(dev_info_t *dip, void *arg)
{
	smmu_dev_rc_t *rc = arg;

	if (ddi_prop_get_int(DDI_DEV_T_ANY, dip, DDI_PROP_DONTPASS,
	    "pci-segment", -1) != (int)rc->sdr_segment) {
		return (DDI_WALK_CONTINUE);
	}

	rc->sdr_dip = dip;
	return (DDI_WALK_TERMINATE);
}

/*
 * The offset of a function's ATS capability, or 0.  The list is the
 * device's own, so it is followed for a bounded number of steps and only
 * to offsets an extended capability can have.
 */
static uint16_t
smmu_dev_ats_cap(dev_info_t *rcdip, uint16_t bdf)
{
	uint16_t off = PCIE_EXT_CAP;

	for (uint_t i = 0; i < SMMU_DEV_MAXCAPS; i++) {
		uint32_t hdr = pci_cfgacc_get32(rcdip, bdf, off);

		if (hdr == PCI_EINVAL32 || hdr == 0)
			return (0);
		if ((hdr & PCIE_EXT_CAP_ID_MASK) == PCIE_EXT_CAP_ID_ATS)
			return (off);

		off = (hdr >> PCIE_EXT_CAP_NEXT_PTR_SHIFT) &
		    PCIE_EXT_CAP_NEXT_PTR_MASK;
		if (off < PCIE_EXT_CAP || (off & 0x3) != 0 ||
		    off > PCIE_CONF_HDR_SIZE - 8) {
			return (0);
		}
	}

	return (0);
}

/*
 * Whether ATS is wanted and possible for a function, and if so its root
 * complex and capability.
 */
static boolean_t
smmu_dev_ats_wanted(smmu_t *sc, uint32_t segment, uint16_t bdf, uint32_t sid,
    dev_info_t **rcdipp, uint16_t *capp)
{
	smmu_dev_rc_t rc = { .sdr_segment = segment };
	const acpidev_iort_stream_t *st;
	boolean_t rc_ats = B_FALSE;

	if (!smmu_dev_prop_set("smmu_ats"))
		return (B_FALSE);

	for (st = sc->smmu_iort->aiu_streams; st != NULL; st = st->ais_next) {
		if (st->ais_type == ACPIDEV_IORT_STREAM_PCI &&
		    st->ais_segment == segment && st->ais_ats &&
		    sid >= st->ais_sid_first && sid <= st->ais_sid_last) {
			rc_ats = B_TRUE;
		}
	}

	if (!(sc->smmu_idr0 & SMMU_IDR0_ATS) || !rc_ats) {
		dev_err(sc->smmu_dip, CE_NOTE, "stream 0x%x: no ATS: not "
		    "supported by the SMMU or the root complex", sid);
		return (B_FALSE);
	}

	ndi_devi_enter(ddi_root_node());
	ddi_walk_devs(ddi_get_child(ddi_root_node()), smmu_dev_find_rc, &rc);
	ndi_devi_exit(ddi_root_node());

	/*
	 * Configuration space is reached through the root complex, which
	 * may not have attached yet.
	 */
	if (rc.sdr_dip != NULL && !i_ddi_devi_attached(rc.sdr_dip) &&
	    i_ddi_attach_node_hierarchy(rc.sdr_dip) != DDI_SUCCESS) {
		rc.sdr_dip = NULL;
	}

	if (rc.sdr_dip == NULL ||
	    (*capp = smmu_dev_ats_cap(rc.sdr_dip, bdf)) == 0) {
		dev_err(sc->smmu_dip, CE_NOTE, "stream 0x%x: no ATS: %s", sid,
		    rc.sdr_dip == NULL ? "its root complex did not attach" :
		    "the device has no ATS capability");
		return (B_FALSE);
	}

	*rcdipp = rc.sdr_dip;
	return (B_TRUE);
}

/*
 * Map installed memory 1:1.  It is done in pieces that end on 2MB
 * boundaries so that a piece already mapped for a reserved memory range
 * can be skipped.
 */
static int
smmu_dev_identity(smmu_domain_t *dom)
{
	int err = 0;

	memlist_read_lock();
	for (struct memlist *ml = phys_install; ml != NULL && err == 0;
	    ml = ml->ml_next) {
		uint64_t cur = P2ROUNDUP(ml->ml_address, SMMU_PT_PAGESIZE);
		uint64_t end = P2ALIGN(ml->ml_address + ml->ml_size,
		    SMMU_PT_PAGESIZE);

		while (cur < end && err == 0) {
			uint64_t next = MIN(end,
			    P2ALIGN(cur, SMMU_PT_BLOCKSIZE) +
			    SMMU_PT_BLOCKSIZE);

			err = smmu_dom_map_identity(dom, cur, next - cur,
			    SMMU_PROT_READ | SMMU_PROT_WRITE);
			if (err == EEXIST)
				err = 0;
			cur = next;
		}
	}
	memlist_read_unlock();

	return (err);
}

/*
 * Move one stream from bypass to a new domain.  The stream aborts while it
 * changes over, and stays aborting if the change fails part way.
 */
static int
smmu_dev_stage1(smmu_t *sc, uint32_t segment, uint16_t bdf, uint32_t sid)
{
	smmu_dev_walk_t walk = { 0 };
	const acpidev_iort_stream_t *st;
	smmu_domain_t *dom;
	dev_info_t *rcdip = NULL;
	uint16_t atscap = 0;
	uint_t nrmr = 0;
	boolean_t ats;
	int err;

	if ((err = smmu_dom_create(sc, SMMU_DEV_IOVA_BASE,
	    SMMU_DEV_IOVA_END - SMMU_DEV_IOVA_BASE, &dom)) != 0) {
		return (err);
	}

	for (st = sc->smmu_iort->aiu_streams; st != NULL; st = st->ais_next) {
		if (sid < st->ais_sid_first || sid > st->ais_sid_last)
			continue;

		for (uint_t i = 0; i < st->ais_nrmr; i++, nrmr++) {
			if ((err = smmu_dom_map_identity(dom,
			    st->ais_rmr[i].airm_base, st->ais_rmr[i].airm_len,
			    SMMU_PROT_READ | SMMU_PROT_WRITE)) != 0) {
				dev_err(sc->smmu_dip, CE_WARN, "stream 0x%x: "
				    "cannot map reserved memory 0x%" PRIx64
				    ": error %d", sid,
				    st->ais_rmr[i].airm_base, err);
				goto fail;
			}
		}
	}

	if (smmu_dev_prop_set("smmu_identity_unsafe")) {
		dev_err(sc->smmu_dip, CE_WARN, "stream 0x%x: "
		    "smmu_identity_unsafe is set: the device can reach all "
		    "of memory", sid);
		if ((err = smmu_dev_identity(dom)) != 0) {
			dev_err(sc->smmu_dip, CE_WARN, "stream 0x%x: cannot "
			    "map installed memory: error %d", sid, err);
			goto fail;
		}
	}

	walk.sdw_dom = dom;
	ndi_devi_enter(ddi_root_node());
	ddi_walk_devs(ddi_get_child(ddi_root_node()), smmu_dev_doorbell,
	    &walk);
	ndi_devi_exit(ddi_root_node());
	if ((err = walk.sdw_err) != 0) {
		dev_err(sc->smmu_dip, CE_WARN, "stream 0x%x: cannot map an "
		    "MSI doorbell: error %d", sid, err);
		goto fail;
	}

	ats = smmu_dev_ats_wanted(sc, segment, bdf, sid, &rcdip, &atscap);
	if ((err = smmu_stream_attach(sc, sid, dom, ats)) != 0)
		goto fail;

	dev_err(sc->smmu_dip, CE_NOTE, "stream 0x%x: ASID %u, I/O addresses "
	    "0x%" PRIx64 "-0x%" PRIx64 ", %u reserved memory ranges and %u "
	    "MSI doorbells mapped 1:1", sid, dom->sd_asid,
	    (uint64_t)SMMU_DEV_IOVA_BASE, (uint64_t)SMMU_DEV_IOVA_END - 1,
	    nrmr, walk.sdw_ndoorbells);

	/*
	 * The SMMU answers translation requests from here on, so the device
	 * can be told to make them.  The smallest translation unit is 4KB.
	 */
	if (ats) {
		uint16_t cap = pci_cfgacc_get16(rcdip, bdf,
		    atscap + PCIE_ATS_CAP);
		uint16_t ctl = pci_cfgacc_get16(rcdip, bdf,
		    atscap + PCIE_ATS_CTL);

		pci_cfgacc_put16(rcdip, bdf, atscap + PCIE_ATS_CTL,
		    (ctl & ~PCIE_ATS_CTL_STU_MASK) | PCIE_ATS_CTL_EN);
		ctl = pci_cfgacc_get16(rcdip, bdf, atscap + PCIE_ATS_CTL);
		dev_err(sc->smmu_dip, CE_NOTE, "stream 0x%x: ATS %s in the "
		    "device (capability 0x%x, control 0x%x)", sid,
		    (ctl & PCIE_ATS_CTL_EN) ? "on" : "did not turn on", cap,
		    ctl);
	}

	return (0);

fail:
	(void) smmu_dom_destroy(dom);
	return (err);
}

/*
 * Parse one hexadecimal field of at most max, ending at delim.
 */
static boolean_t
smmu_dev_field(const char **pp, char delim, uint32_t max, uint32_t *valp)
{
	const char *p = *pp;
	uint32_t val = 0;
	uint_t ndigits = 0;

	for (; ; p++, ndigits++) {
		uint_t digit;

		if (*p >= '0' && *p <= '9')
			digit = *p - '0';
		else if (*p >= 'a' && *p <= 'f')
			digit = *p - 'a' + 10;
		else if (*p >= 'A' && *p <= 'F')
			digit = *p - 'A' + 10;
		else
			break;

		if (ndigits >= 4)
			return (B_FALSE);
		val = (val << 4) | digit;
	}

	if (ndigits == 0 || val > max || *p != delim)
		return (B_FALSE);

	*pp = (delim == '\0') ? p : p + 1;
	*valp = val;
	return (B_TRUE);
}

/*
 * Walk the list.  With sc NULL this only checks its form.
 */
static boolean_t
smmu_dev_list(smmu_t *sc, const char *list)
{
	const char *p = list;

	for (;;) {
		uint32_t seg, bus, dev, func, sid;
		dev_info_t *dip;
		const char *end;
		char delim;

		for (end = p; *end != '\0' && *end != ','; end++)
			;
		delim = *end;

		if (!smmu_dev_field(&p, '/', UINT16_MAX, &seg) ||
		    !smmu_dev_field(&p, '/', UINT8_MAX, &bus) ||
		    !smmu_dev_field(&p, '/', PCI_MAX_DEVICES - 1, &dev) ||
		    !smmu_dev_field(&p, delim, PCI_MAX_FUNCTIONS - 1, &func)) {
			return (B_FALSE);
		}

		if (sc != NULL && acpidev_iort_pci_stream(seg,
		    bus << 8 | dev << 3 | func, &dip, &sid) &&
		    dip == sc->smmu_dip) {
			int err = smmu_dev_stage1(sc, seg,
			    bus << 8 | dev << 3 | func, sid);

			if (err != 0) {
				dev_err(sc->smmu_dip, CE_WARN, "stream 0x%x: "
				    "stage 1 setup failed: error %d", sid,
				    err);
			}
		}

		if (delim == '\0')
			return (B_TRUE);
		p = end + 1;
	}
}

void
smmu_dev_init(smmu_t *sc)
{
	dev_info_t *root = ddi_root_node();
	char *val;

	if (!ddi_prop_exists(DDI_DEV_T_ANY, root, DDI_PROP_DONTPASS,
	    "smmu_stage1")) {
		return;
	}

	if (ddi_prop_lookup_string(DDI_DEV_T_ANY, root, DDI_PROP_DONTPASS,
	    "smmu_stage1", &val) != DDI_PROP_SUCCESS) {
		dev_err(sc->smmu_dip, CE_WARN, "smmu_stage1 is not a string; "
		    "ignored");
		return;
	}

	if (!smmu_dev_list(NULL, val)) {
		dev_err(sc->smmu_dip, CE_WARN, "smmu_stage1 is not a list of "
		    "PCI functions; ignored");
	} else {
		(void) smmu_dev_list(sc, val);
	}
	ddi_prop_free(val);
}
