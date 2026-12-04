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
 */

#include <sys/types.h>
#include <sys/cmn_err.h>
#include <sys/ddi.h>
#include <sys/gic_reg.h>
#include <sys/pci.h>
#include <sys/smmu_impl.h>
#include <sys/sunddi.h>
#include <sys/sunndi.h>
#include <sys/sysmacros.h>

/* I/O addresses handed out to a translated stream. */
#define	SMMU_DEV_IOVA_BASE	0x10000000ULL
#define	SMMU_DEV_IOVA_END	0xa0000000ULL

/* The 64KB frame of an ITS that holds GITS_TRANSLATER. */
#define	SMMU_ITS_FRAME		0x10000ULL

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

/*
 * Move one stream from bypass to a new domain.  The stream aborts while it
 * changes over, and stays aborting if the change fails part way.
 */
static int
smmu_dev_stage1(smmu_t *sc, uint32_t sid)
{
	smmu_dev_walk_t walk = { 0 };
	const acpidev_iort_stream_t *st;
	smmu_domain_t *dom;
	uint_t nrmr = 0;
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

	if ((err = smmu_stream_attach(sc, sid, dom)) != 0)
		goto fail;

	dev_err(sc->smmu_dip, CE_NOTE, "stream 0x%x: ASID %u, I/O addresses "
	    "0x%" PRIx64 "-0x%" PRIx64 ", %u reserved memory ranges and %u "
	    "MSI doorbells mapped 1:1", sid, dom->sd_asid,
	    (uint64_t)SMMU_DEV_IOVA_BASE, (uint64_t)SMMU_DEV_IOVA_END - 1,
	    nrmr, walk.sdw_ndoorbells);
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
			int err = smmu_dev_stage1(sc, sid);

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
