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
 * the MSI doorbell of the ITS that the IORT routes it to are mapped 1:1, and
 * nothing else is mapped.  Its I/O addresses come from below 4GB for DMA
 * handles that need that and from above 16GB otherwise.  The memory windows
 * of its root complex are left out, as a transaction to an address in them
 * is routed by a bridge and never reaches the SMMU.  A function on the list
 * never does DMA untranslated: its stream aborts from the moment its SMMU is
 * enabled until its domain is ready, and if anything prevents that it goes
 * on aborting and its DMA handles cannot be allocated.  If the list is not
 * exactly of that form, or is too long, no SMMU is enabled at all.
 *
 * smmu_ats (boot property, default absent).  When "1", ATS is turned on for
 * each of those functions that has the capability, where the SMMU and the
 * root complex support it: the SMMU answers the device's translation
 * requests from the domain and the device may send translated transactions.
 */

#include <sys/types.h>
#include <sys/cmn_err.h>
#include <sys/ddi.h>
#include <sys/ddi_impldefs.h>
#include <sys/ddi_implfuncs.h>
#include <sys/gic_reg.h>
#include <sys/kmem.h>
#include <sys/kstat.h>
#include <sys/pci.h>
#include <sys/pci_cfgacc.h>
#include <sys/pcie.h>
#include <sys/smmu_impl.h>
#include <sys/sunddi.h>
#include <sys/sunndi.h>
#include <sys/sysmacros.h>
#include <sys/time.h>

/* I/O addresses handed out to a translated stream. */
#define	SMMU_DEV_IOVA_BASE	0x10000000ULL
#define	SMMU_DEV_IOVA_END	0xa0000000ULL
#define	SMMU_DEV_IOVA_HI_BASE	0x400000000ULL
#define	SMMU_DEV_IOVA_HI_END	(1ULL << SMMU_PT_IAS)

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
	uint32_t		sdw_trid;
	uint_t			sdw_ndoorbells;
	int			sdw_err;
} smmu_dev_walk_t;

/* The functions that smmu_stage1 names. */
#define	SMMU_DEV_MAXSEL		16

typedef struct smmu_dev_sel {
	uint32_t		sds_segment;
	uint16_t		sds_bdf;
} smmu_dev_sel_t;

static smmu_dev_sel_t smmu_dev_sel[SMMU_DEV_MAXSEL];
static uint_t smmu_dev_nsel;
static boolean_t smmu_dev_bad;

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

	if (name == NULL || strcmp(name, "gicv3_its") != 0 ||
	    ddi_prop_get_int(DDI_DEV_T_ANY, dip, DDI_PROP_DONTPASS,
	    "illumos,translation-id", -1) != (int)w->sdw_trid) {
		return (DDI_WALK_CONTINUE);
	}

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
    dev_info_t *rcdip, uint16_t *capp)
{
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

	if ((*capp = smmu_dev_ats_cap(rcdip, bdf)) == 0) {
		dev_err(sc->smmu_dip, CE_NOTE, "stream 0x%x: no ATS: the "
		    "device has no ATS capability", sid);
		return (B_FALSE);
	}

	return (B_TRUE);
}

/*
 * The root complex of a segment, attached: configuration space is reached
 * through it, and it may not have attached yet.
 */
static dev_info_t *
smmu_dev_rc(uint32_t segment)
{
	smmu_dev_rc_t rc = { .sdr_segment = segment };

	ndi_devi_enter(ddi_root_node());
	ddi_walk_devs(ddi_get_child(ddi_root_node()), smmu_dev_find_rc, &rc);
	ndi_devi_exit(ddi_root_node());

	if (rc.sdr_dip != NULL && !i_ddi_devi_attached(rc.sdr_dip) &&
	    i_ddi_attach_node_hierarchy(rc.sdr_dip) != DDI_SUCCESS) {
		return (NULL);
	}

	return (rc.sdr_dip);
}

/*
 * Keep the memory windows of a root complex, as its "ranges" property has
 * them, out of a domain's I/O addresses.
 */
static int
smmu_dev_windows(smmu_domain_t *dom, dev_info_t *rcdip, uint_t *nwinp)
{
	uint_t ncells, pac, stride;
	int *cells, err = 0;

	if (ddi_prop_get_int(DDI_DEV_T_ANY, rcdip, DDI_PROP_DONTPASS,
	    "#address-cells", 0) != 3 ||
	    ddi_prop_get_int(DDI_DEV_T_ANY, rcdip, DDI_PROP_DONTPASS,
	    "#size-cells", 0) != 2) {
		return (EINVAL);
	}
	pac = ddi_prop_get_int(DDI_DEV_T_ANY, ddi_get_parent(rcdip),
	    DDI_PROP_DONTPASS, "#address-cells", 2);
	if (pac != 1 && pac != 2)
		return (EINVAL);
	stride = 3 + pac + 2;

	if (ddi_prop_lookup_int_array(DDI_DEV_T_ANY, rcdip, DDI_PROP_DONTPASS,
	    "ranges", &cells, &ncells) != DDI_PROP_SUCCESS) {
		return (ENOENT);
	}

	*nwinp = 0;
	for (uint_t i = 0; err == 0 && ncells - i >= stride; i += stride) {
		const uint32_t *c = (const uint32_t *)&cells[i];
		uint64_t base = (uint64_t)c[1] << 32 | c[2];
		uint64_t len = (uint64_t)c[stride - 2] << 32 | c[stride - 1];
		uint64_t end;

		if ((c[0] & PCI_REG_ADDR_M) != PCI_ADDR_MEM32 &&
		    (c[0] & PCI_REG_ADDR_M) != PCI_ADDR_MEM64) {
			continue;
		}
		if (len == 0 || len > UINT64_MAX - SMMU_PT_PAGESIZE - base) {
			err = EINVAL;
			break;
		}

		end = P2ROUNDUP(base + len, SMMU_PT_PAGESIZE);
		base = P2ALIGN(base, SMMU_PT_PAGESIZE);
		if ((err = smmu_dom_reserve(dom, base, end - base)) == 0)
			(*nwinp)++;
	}
	ddi_prop_free(cells);

	return (err);
}

/*
 * The "stream_<StreamID>" kstat of a translated stream: what its device has
 * mapped and how long the SMMU and the device took to forget mappings.
 */
typedef struct smmu_dev_kstat {
	kstat_named_t		sdk_maps;
	kstat_named_t		sdk_mapped_bytes;
	kstat_named_t		sdk_peak_mapped_bytes;
	kstat_named_t		sdk_binds;
	kstat_named_t		sdk_unbinds;
	kstat_named_t		sdk_invalidations;
	kstat_named_t		sdk_invalidation_max_us;
	kstat_named_t		sdk_tables;
	kstat_named_t		sdk_events;
} smmu_dev_kstat_t;

typedef struct smmu_dev_stat {
	smmu_domain_t		*sds_dom;
	uint32_t		sds_sid;
} smmu_dev_stat_t;

static int
smmu_dev_kstat_update(kstat_t *ksp, int rw)
{
	smmu_dev_stat_t *sds = ksp->ks_private;
	smmu_dev_kstat_t *sdk = ksp->ks_data;
	smmu_domain_t *dom = sds->sds_dom;
	smmu_t *sc = dom->sd_sc;

	if (rw == KSTAT_WRITE)
		return (EACCES);

	mutex_enter(&dom->sd_lock);
	sdk->sdk_maps.value.ui64 = dom->sd_nmaps;
	sdk->sdk_mapped_bytes.value.ui64 = dom->sd_mapped;
	sdk->sdk_peak_mapped_bytes.value.ui64 = dom->sd_peak;
	sdk->sdk_binds.value.ui64 = dom->sd_nbinds;
	sdk->sdk_unbinds.value.ui64 = dom->sd_nunbinds;
	sdk->sdk_invalidations.value.ui64 = dom->sd_ninval;
	sdk->sdk_invalidation_max_us.value.ui64 =
	    dom->sd_inval_max / (NANOSEC / MICROSEC);
	sdk->sdk_tables.value.ui64 = dom->sd_pt.spt_ntables;
	mutex_exit(&dom->sd_lock);

	sdk->sdk_events.value.ui64 = 0;
	mutex_enter(&sc->smmu_evtq_lock);
	for (uint_t i = 0; i < SMMU_NFAULTS; i++) {
		if (sc->smmu_faults[i].sf_count != 0 &&
		    sc->smmu_faults[i].sf_sid == sds->sds_sid) {
			sdk->sdk_events.value.ui64 =
			    sc->smmu_faults[i].sf_count;
		}
	}
	mutex_exit(&sc->smmu_evtq_lock);

	return (0);
}

static void
smmu_dev_kstat(smmu_domain_t *dom, uint32_t sid)
{
	smmu_dev_kstat_t *sdk;
	smmu_dev_stat_t *sds;
	char name[KSTAT_STRLEN];
	kstat_t *ksp;

	(void) snprintf(name, sizeof (name), "stream_%x", sid);
	if ((ksp = kstat_create("smmu", ddi_get_instance(dom->sd_sc->smmu_dip),
	    name, "iommu", KSTAT_TYPE_NAMED,
	    sizeof (*sdk) / sizeof (kstat_named_t), 0)) == NULL) {
		return;
	}

	sdk = ksp->ks_data;
	kstat_named_init(&sdk->sdk_maps, "maps", KSTAT_DATA_UINT64);
	kstat_named_init(&sdk->sdk_mapped_bytes, "mapped_bytes",
	    KSTAT_DATA_UINT64);
	kstat_named_init(&sdk->sdk_peak_mapped_bytes, "peak_mapped_bytes",
	    KSTAT_DATA_UINT64);
	kstat_named_init(&sdk->sdk_binds, "binds", KSTAT_DATA_UINT64);
	kstat_named_init(&sdk->sdk_unbinds, "unbinds", KSTAT_DATA_UINT64);
	kstat_named_init(&sdk->sdk_invalidations, "invalidations",
	    KSTAT_DATA_UINT64);
	kstat_named_init(&sdk->sdk_invalidation_max_us,
	    "invalidation_max_us", KSTAT_DATA_UINT64);
	kstat_named_init(&sdk->sdk_tables, "tables", KSTAT_DATA_UINT64);
	kstat_named_init(&sdk->sdk_events, "events", KSTAT_DATA_UINT64);

	sds = kmem_zalloc(sizeof (*sds), KM_SLEEP);
	sds->sds_dom = dom;
	sds->sds_sid = sid;
	ksp->ks_private = sds;
	ksp->ks_update = smmu_dev_kstat_update;
	kstat_install(ksp);
}

/*
 * The translation ID of the ITS that the IORT routes a function's MSIs to.
 */
static boolean_t
smmu_dev_its(uint32_t segment, uint16_t bdf, uint32_t *tridp)
{
	acpidev_iort_rc_t *rc = acpidev_iort_lookup_rc(segment);

	if (rc == NULL || rc->air_v2m)
		return (B_FALSE);

	if (rc->air_simple) {
		*tridp = rc->air_its_trid;
		return (B_TRUE);
	}

	for (uint32_t i = 0; i < rc->air_nmaps; i++) {
		const acpidev_iort_map_t *m = &rc->air_maps[i];

		if (bdf >= m->aim_rid_base &&
		    bdf - m->aim_rid_base < m->aim_rid_count) {
			*tridp = m->aim_its_trid;
			return (B_TRUE);
		}
	}

	return (B_FALSE);
}

/*
 * Give one stream, which has had an abort entry since its SMMU was enabled,
 * a domain and switch it to stage 1.
 */
static int
smmu_dev_stage1(smmu_t *sc, uint32_t segment, uint16_t bdf, uint32_t sid)
{
	smmu_dev_walk_t walk = { 0 };
	const acpidev_iort_stream_t *st;
	smmu_domain_t *dom;
	smmu_attach_t *sa;
	dev_info_t *rcdip;
	uint16_t atscap = 0;
	uint_t nrmr = 0, nwin = 0;
	boolean_t ats;
	int err;

	if ((rcdip = smmu_dev_rc(segment)) == NULL) {
		dev_err(sc->smmu_dip, CE_WARN, "stream 0x%x: its root complex "
		    "did not attach", sid);
		return (ENXIO);
	}

	if ((err = smmu_dom_create(sc, SMMU_DEV_IOVA_BASE,
	    SMMU_DEV_IOVA_END - SMMU_DEV_IOVA_BASE, &dom)) != 0) {
		return (err);
	}

	if ((err = smmu_dom_add_span(dom, SMMU_DEV_IOVA_HI_BASE,
	    SMMU_DEV_IOVA_HI_END - SMMU_DEV_IOVA_HI_BASE)) != 0 ||
	    (err = smmu_dev_windows(dom, rcdip, &nwin)) != 0) {
		dev_err(sc->smmu_dip, CE_WARN, "stream 0x%x: cannot set up "
		    "its I/O addresses: error %d", sid, err);
		goto fail;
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

	walk.sdw_dom = dom;
	if (smmu_dev_its(segment, bdf, &walk.sdw_trid)) {
		ndi_devi_enter(ddi_root_node());
		ddi_walk_devs(ddi_get_child(ddi_root_node()),
		    smmu_dev_doorbell, &walk);
		ndi_devi_exit(ddi_root_node());
	}
	if ((err = walk.sdw_err) != 0) {
		dev_err(sc->smmu_dip, CE_WARN, "stream 0x%x: cannot map its "
		    "MSI doorbell: error %d", sid, err);
		goto fail;
	}

	/* Once there is an attachment the domain is the stream's for good. */
	ats = smmu_dev_ats_wanted(sc, segment, bdf, sid, rcdip, &atscap);
	if ((err = smmu_stream_attach(sc, sid, dom, ats, &sa)) != 0) {
		if (sa == NULL)
			goto fail;
		return (err);
	}

	dev_err(sc->smmu_dip, CE_NOTE, "stream 0x%x: ASID %u, I/O addresses "
	    "0x%" PRIx64 "-0x%" PRIx64 " and 0x%" PRIx64 "-0x%" PRIx64
	    " less %u bridge windows, %u reserved memory ranges and %u MSI "
	    "doorbells mapped 1:1", sid, dom->sd_asid,
	    (uint64_t)SMMU_DEV_IOVA_BASE, (uint64_t)SMMU_DEV_IOVA_END - 1,
	    (uint64_t)SMMU_DEV_IOVA_HI_BASE,
	    (uint64_t)SMMU_DEV_IOVA_HI_END - 1, nwin, nrmr,
	    walk.sdw_ndoorbells);
	smmu_dev_kstat(dom, sid);

	/*
	 * The SMMU answers translation requests from here on, so the device
	 * can be told to make them.  The smallest translation unit is 4KB.
	 * A function that is not there reads as all ones.
	 */
	if (ats) {
		uint16_t cap = pci_cfgacc_get16(rcdip, bdf,
		    atscap + PCIE_ATS_CAP);
		uint16_t ctl = pci_cfgacc_get16(rcdip, bdf,
		    atscap + PCIE_ATS_CTL);
		boolean_t on = B_FALSE;

		if (ctl != PCI_EINVAL16) {
			pci_cfgacc_put16(rcdip, bdf, atscap + PCIE_ATS_CTL,
			    (ctl & ~PCIE_ATS_CTL_STU_MASK) | PCIE_ATS_CTL_EN);
			ctl = pci_cfgacc_get16(rcdip, bdf,
			    atscap + PCIE_ATS_CTL);
			on = (ctl != PCI_EINVAL16 &&
			    (ctl & PCIE_ATS_CTL_EN) != 0);
		}
		if (on) {
			sa->sa_rcdip = rcdip;
			sa->sa_bdf = bdf;
			sa->sa_atscap = atscap;
		}
		dev_err(sc->smmu_dip, CE_NOTE, "stream 0x%x: ATS %s in the "
		    "device (capability 0x%x, control 0x%x)", sid,
		    on ? "on" : "did not turn on", cap, ctl);
	}

	return (0);

fail:
	(void) smmu_dom_destroy(dom);
	return (err);
}

/*
 * Before the SMMU is turned off for a reset, the functions with ATS on are
 * told to stop using it and to drop the translations they hold.
 */
void
smmu_dev_ats_off(smmu_t *sc)
{
	uint32_t sids[SMMU_DOM_MAXATS];
	smmu_attach_t *sa;
	uint_t n = 0;
	int err = 0;

	mutex_enter(&sc->smmu_strtab_lock);
	for (sa = avl_first(&sc->smmu_attached); sa != NULL;
	    sa = AVL_NEXT(&sc->smmu_attached, sa)) {
		uint16_t ctl;

		if (sa->sa_rcdip == NULL)
			continue;

		ctl = pci_cfgacc_get16(sa->sa_rcdip, sa->sa_bdf,
		    sa->sa_atscap + PCIE_ATS_CTL);
		if (ctl != PCI_EINVAL16) {
			pci_cfgacc_put16(sa->sa_rcdip, sa->sa_bdf,
			    sa->sa_atscap + PCIE_ATS_CTL,
			    ctl & ~PCIE_ATS_CTL_EN);
		}
		sa->sa_rcdip = NULL;

		sids[n++] = sa->sa_sid;
		if (n == SMMU_DOM_MAXATS) {
			if (smmu_atc_invalidate(sc, sids, n, 0, 0, 0) != 0)
				err = EIO;
			n = 0;
		}
	}
	if (smmu_atc_invalidate(sc, sids, n, 0, 0, 0) != 0)
		err = EIO;
	mutex_exit(&sc->smmu_strtab_lock);

	if (err != 0) {
		dev_err(sc->smmu_dip, CE_WARN, "a device did not drop its "
		    "ATS translations before the reset");
	}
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

static boolean_t
smmu_dev_list(const char *list)
{
	const char *p = list;

	for (;;) {
		uint32_t seg, bus, dev, func;
		const char *end;
		char delim;

		for (end = p; *end != '\0' && *end != ','; end++)
			;
		delim = *end;

		if (smmu_dev_nsel == SMMU_DEV_MAXSEL ||
		    !smmu_dev_field(&p, '/', UINT16_MAX, &seg) ||
		    !smmu_dev_field(&p, '/', UINT8_MAX, &bus) ||
		    !smmu_dev_field(&p, '/', PCI_MAX_DEVICES - 1, &dev) ||
		    !smmu_dev_field(&p, delim, PCI_MAX_FUNCTIONS - 1, &func)) {
			return (B_FALSE);
		}

		smmu_dev_sel[smmu_dev_nsel].sds_segment = seg;
		smmu_dev_sel[smmu_dev_nsel].sds_bdf =
		    bus << 8 | dev << 3 | func;
		smmu_dev_nsel++;

		if (delim == '\0')
			return (B_TRUE);
		p = end + 1;
	}
}

/*
 * Read smmu_stage1, once, when the module is loaded.
 */
void
smmu_dev_parse(void)
{
	dev_info_t *root = ddi_root_node();
	char *val;

	if (!ddi_prop_exists(DDI_DEV_T_ANY, root, DDI_PROP_DONTPASS,
	    "smmu_stage1")) {
		return;
	}

	if (ddi_prop_lookup_string(DDI_DEV_T_ANY, root, DDI_PROP_DONTPASS,
	    "smmu_stage1", &val) != DDI_PROP_SUCCESS) {
		smmu_dev_bad = B_TRUE;
	} else {
		smmu_dev_bad = !smmu_dev_list(val);
		ddi_prop_free(val);
	}

	if (smmu_dev_bad) {
		smmu_dev_nsel = 0;
		cmn_err(CE_WARN, "smmu: smmu_stage1 is not a list of at most "
		    "%u PCI functions; no SMMU will be enabled",
		    SMMU_DEV_MAXSEL);
	}

	for (uint_t i = 0; i < smmu_dev_nsel; i++) {
		const smmu_dev_sel_t *sel = &smmu_dev_sel[i];
		dev_info_t *dip;
		uint32_t sid;

		if (!acpidev_iort_pci_stream(sel->sds_segment, sel->sds_bdf,
		    &dip, &sid)) {
			cmn_err(CE_WARN, "smmu: smmu_stage1 names %x/%x/%x/%x, "
			    "which the IORT routes to no SMMU: its DMA "
			    "handles will be refused", sel->sds_segment,
			    sel->sds_bdf >> 8, (sel->sds_bdf >> 3) & 0x1f,
			    sel->sds_bdf & 0x7);
		}
	}
}

boolean_t
smmu_dev_config_ok(void)
{
	return (!smmu_dev_bad);
}

boolean_t
smmu_dev_selected(uint32_t segment, uint16_t bdf)
{
	for (uint_t i = 0; i < smmu_dev_nsel; i++) {
		if (smmu_dev_sel[i].sds_segment == segment &&
		    smmu_dev_sel[i].sds_bdf == bdf) {
			return (B_TRUE);
		}
	}

	return (B_FALSE);
}

/*
 * Whether a StreamID of this SMMU is that of a function on the list.
 */
boolean_t
smmu_dev_sid_selected(smmu_t *sc, uint32_t sid)
{
	for (uint_t i = 0; i < smmu_dev_nsel; i++) {
		dev_info_t *dip;
		uint32_t s;

		if (acpidev_iort_pci_stream(smmu_dev_sel[i].sds_segment,
		    smmu_dev_sel[i].sds_bdf, &dip, &s) &&
		    dip == sc->smmu_dip && s == sid) {
			return (B_TRUE);
		}
	}

	return (B_FALSE);
}

/*
 * Called when an SMMU has attached.  If it was enabled, its functions on
 * the list are switched to stage 1; one that cannot be is recorded as
 * failed, and keeps its abort entry.  If it was not enabled they stay as
 * the firmware left them, and their DMA handles are refused.
 */
void
smmu_dev_init(smmu_t *sc)
{
	for (uint_t i = 0; i < smmu_dev_nsel; i++) {
		const smmu_dev_sel_t *sel = &smmu_dev_sel[i];
		dev_info_t *dip;
		uint32_t sid;
		int err;

		if (!acpidev_iort_pci_stream(sel->sds_segment, sel->sds_bdf,
		    &dip, &sid) || dip != sc->smmu_dip) {
			continue;
		}

		if (!(sc->smmu_flags & SMMU_F_ENABLED)) {
			dev_err(sc->smmu_dip, CE_WARN, "smmu_stage1 names "
			    "%x/%x/%x/%x behind this SMMU, which is not "
			    "enabled: its DMA handles will be refused",
			    sel->sds_segment, sel->sds_bdf >> 8,
			    (sel->sds_bdf >> 3) & 0x1f, sel->sds_bdf & 0x7);
			continue;
		}

		if ((err = smmu_dev_stage1(sc, sel->sds_segment, sel->sds_bdf,
		    sid)) != 0) {
			dev_err(sc->smmu_dip, CE_WARN, "stream 0x%x: stage 1 "
			    "setup failed: error %d", sid, err);
			smmu_stream_fail(sc, sid);
		}
	}
}
