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
 * SMMUv3 nodes of the IORT.
 *
 * Each SMMUv3 node becomes an "iommu" child of the root node for the smmu
 * driver.  The ID mappings of root complex, named component and reserved
 * memory range nodes that name an SMMUv3 as their output are kept as the
 * StreamID ranges of that SMMU.
 */

#include <sys/types.h>
#include <sys/sunddi.h>
#include <sys/sunndi.h>
#include <sys/ddi_subrdefs.h>
#include <sys/ddi_impldefs.h>
#include <sys/kmem.h>
#include <sys/cmn_err.h>
#include <sys/stddef.h>
#include <sys/obpdefs.h>
#include <sys/sysmacros.h>
#include <sys/gic_reg.h>
#include <sys/acpi/acpi.h>
#include <sys/acpica.h>
#include <sys/acpidev_gic.h>
#include <sys/acpidev_iort.h>

/* The ACPICA in the tree predates IORT revision E.b. */
#define	IORT_NODE_RMR		0x06

/* Register pages 0 and 1, of 64KB each (IHI 0070, 6.1). */
#define	IORT_SMMU_V3_PAGESIZE	0x10000
#define	IORT_SMMU_V3_REGSIZE	(2 * IORT_SMMU_V3_PAGESIZE)

#define	IORT_PCI_RID_MAX	0xffff

/*
 * Bounds on the work a table can ask for: the pairwise check of requester
 * ID ranges, and the directory walk that checks an output reference.
 */
#define	IORT_SMMU_MAXSTREAMS	4096
#define	IORT_SMMU_MAXNODES	4096
#define	IORT_SMMU_MAXMAPPINGS	65536

#define	IORT_NODE_HDRSIZE	offsetof(ACPI_IORT_NODE, NodeData)
/* Flags, descriptor count and descriptor offset; 20 byte descriptors. */
#define	IORT_RMR_SIZE		(3 * sizeof (uint32_t))
#define	IORT_RMR_DESC_SIZE	20
#define	IORT_RMR_MAXDESC	64
/* Remapping permitted, access privileged and eight bits of attributes. */
#define	IORT_RMR_FLAGS		0x3ffU
#define	IORT_RMR_ALIGN		0x10000ULL

typedef void (*iort_node_cb_t)(ACPI_TABLE_IORT *, ACPI_IORT_NODE *, uint32_t);

static acpidev_iort_smmu_t *iort_smmu_list = NULL;
static uint_t iort_smmu_nstreams;
static uint_t iort_smmu_nmappings;

/*
 * Set when anything that may route a stream to an SMMUv3 cannot be used.
 * No SMMUv3 is then published: a stream dropped here would abort once its
 * SMMU is enabled, and with conflicting routes there is no right answer.
 */
static boolean_t iort_smmu_bad;

static acpidev_iort_smmu_t *
iort_smmu_find(uint32_t offset)
{
	acpidev_iort_smmu_t *smmu;

	for (smmu = iort_smmu_list; smmu != NULL; smmu = smmu->aiu_next) {
		if (smmu->aiu_offset == offset)
			return (smmu);
	}

	return (NULL);
}

/*
 * Walk the node directory.  With a NULL callback this only checks that
 * every node lies within the table.
 */
static boolean_t
iort_walk_nodes(ACPI_TABLE_IORT *iort, iort_node_cb_t cb)
{
	uint32_t offset = iort->NodeOffset;

	for (uint32_t i = 0; i < iort->NodeCount; i++) {
		ACPI_IORT_NODE *node = acpidev_iort_node_at(iort, offset);

		if (node == NULL || !acpidev_iort_node_len_ok(iort, node,
		    sizeof (ACPI_IORT_NODE))) {
			return (B_FALSE);
		}

		if (cb != NULL)
			cb(iort, node, offset);
		offset += node->Length;
	}

	return (B_TRUE);
}

/*
 * Whether an output reference is the offset of a node.
 */
static boolean_t
iort_is_node(ACPI_TABLE_IORT *iort, uint32_t ref)
{
	uint32_t offset = iort->NodeOffset;

	for (uint32_t i = 0; i < iort->NodeCount && offset <= ref; i++) {
		if (offset == ref)
			return (B_TRUE);
		offset += acpidev_iort_node_at(iort, offset)->Length;
	}

	return (B_FALSE);
}

static void
iort_smmu_add(ACPI_TABLE_IORT *iort, ACPI_IORT_NODE *node, uint32_t offset)
{
	ACPI_IORT_SMMU_V3 *v3;
	acpidev_iort_smmu_t *smmu;

	if (node->Type != ACPI_IORT_NODE_SMMU_V3)
		return;

	if (!acpidev_iort_node_len_ok(iort, node,
	    offsetof(ACPI_IORT_NODE, NodeData) +
	    offsetof(ACPI_IORT_SMMU_V3, Pxm))) {
		cmn_err(CE_WARN, "acpidev: IORT SMMUv3 node too short "
		    "(length %u) at offset 0x%x", node->Length, offset);
		return;
	}

	v3 = (ACPI_IORT_SMMU_V3 *)node->NodeData;

	/*
	 * The other models keep registers at different offsets (the Cavium
	 * CN99xx has the page 1 registers in page 0).
	 */
	if (v3->Model != ACPI_IORT_SMMU_V3_GENERIC) {
		cmn_err(CE_WARN, "acpidev: IORT SMMUv3 node at offset 0x%x "
		    "has unsupported model %u", offset, v3->Model);
		return;
	}

	if (v3->BaseAddress == 0 ||
	    (v3->BaseAddress & (IORT_SMMU_V3_PAGESIZE - 1)) != 0 ||
	    v3->BaseAddress > UINT64_MAX - IORT_SMMU_V3_REGSIZE) {
		cmn_err(CE_WARN, "acpidev: IORT SMMUv3 node at offset 0x%x "
		    "has invalid base address 0x%" PRIx64, offset,
		    v3->BaseAddress);
		iort_smmu_bad = B_TRUE;
		return;
	}

	for (smmu = iort_smmu_list; smmu != NULL; smmu = smmu->aiu_next) {
		if (v3->BaseAddress < smmu->aiu_base + IORT_SMMU_V3_REGSIZE &&
		    smmu->aiu_base < v3->BaseAddress + IORT_SMMU_V3_REGSIZE) {
			cmn_err(CE_WARN, "acpidev: IORT SMMUv3 node at offset "
			    "0x%x overlaps the SMMUv3 at 0x%" PRIx64, offset,
			    smmu->aiu_base);
			iort_smmu_bad = B_TRUE;
			return;
		}
	}

	smmu = kmem_zalloc(sizeof (*smmu), KM_SLEEP);
	smmu->aiu_offset = offset;
	smmu->aiu_base = v3->BaseAddress;
	smmu->aiu_cohacc =
	    (v3->Flags & ACPI_IORT_SMMU_V3_COHACC_OVERRIDE) != 0;
	smmu->aiu_event_gsiv = v3->EventGsiv;
	smmu->aiu_gerr_gsiv = v3->GerrGsiv;
	smmu->aiu_wired = GIC_INTID_IS_SPI(v3->EventGsiv) &&
	    GIC_INTID_IS_SPI(v3->GerrGsiv) && v3->EventGsiv != v3->GerrGsiv;
	smmu->aiu_next = iort_smmu_list;
	iort_smmu_list = smmu;
}

/*
 * Whether any requester ID of a range is already routed to an SMMU.
 */
static boolean_t
iort_pci_routed(uint32_t segment, uint32_t first, uint32_t last)
{
	acpidev_iort_smmu_t *smmu;
	acpidev_iort_stream_t *st;

	for (smmu = iort_smmu_list; smmu != NULL; smmu = smmu->aiu_next) {
		for (st = smmu->aiu_streams; st != NULL; st = st->ais_next) {
			if (st->ais_type == ACPIDEV_IORT_STREAM_PCI &&
			    st->ais_segment == segment &&
			    first <= st->ais_in_last &&
			    st->ais_in_first <= last) {
				return (B_TRUE);
			}
		}
	}

	return (B_FALSE);
}

/*
 * The ID mapping array must not lie over the node's own data: the device
 * name of a named component or the descriptors of a reserved memory range.
 */
static boolean_t
iort_payload_ok(ACPI_IORT_NODE *node)
{
	uint32_t map_first = node->MappingOffset;
	uint32_t map_end = map_first +
	    node->MappingCount * sizeof (ACPI_IORT_ID_MAPPING);

	switch (node->Type) {
	case ACPI_IORT_NODE_PCI_ROOT_COMPLEX:
		return (map_first >= IORT_NODE_HDRSIZE +
		    sizeof (ACPI_IORT_ROOT_COMPLEX));
	case ACPI_IORT_NODE_NAMED_COMPONENT: {
		uint32_t name = IORT_NODE_HDRSIZE +
		    offsetof(ACPI_IORT_NAMED_COMPONENT, DeviceName);

		for (uint32_t off = name; off < map_first; off++) {
			if (((char *)node)[off] == '\0')
				return (B_TRUE);
		}
		return (B_FALSE);
	}
	case IORT_NODE_RMR: {
		uint32_t rmr[3], desc_first, desc_end;

		if (node->Length < IORT_NODE_HDRSIZE + IORT_RMR_SIZE ||
		    map_first < IORT_NODE_HDRSIZE + IORT_RMR_SIZE) {
			return (B_FALSE);
		}

		bcopy(node->NodeData, rmr, sizeof (rmr));
		desc_first = rmr[2];
		if (desc_first < IORT_NODE_HDRSIZE + IORT_RMR_SIZE ||
		    desc_first > node->Length || rmr[1] > IORT_RMR_MAXDESC ||
		    rmr[1] > (node->Length - desc_first) /
		    IORT_RMR_DESC_SIZE) {
			return (B_FALSE);
		}
		desc_end = desc_first + rmr[1] * IORT_RMR_DESC_SIZE;

		return (map_end <= desc_first || desc_end <= map_first);
	}
	default:
		return (B_FALSE);
	}
}

/*
 * Copy the memory ranges of a reserved memory range node, which
 * iort_payload_ok() has checked, sorted by address with adjacent ranges
 * merged.  Returns B_FALSE if the node has reserved flags set or no
 * ranges, or if a range is not 64KB aligned, is empty, wraps or overlaps
 * another.
 */
static boolean_t
iort_rmr_ranges(ACPI_IORT_NODE *node, acpidev_iort_stream_t *st)
{
	uint32_t rmr[3];
	acpidev_iort_rmr_t *r;
	uint_t n = 0, m = 0;

	bcopy(node->NodeData, rmr, sizeof (rmr));
	if ((rmr[0] & ~IORT_RMR_FLAGS) != 0 || rmr[1] == 0)
		return (B_FALSE);
	st->ais_rmr_flags = rmr[0];

	r = kmem_zalloc(rmr[1] * sizeof (*r), KM_SLEEP);
	for (uint32_t d = 0; d < rmr[1]; d++) {
		uint64_t desc[2];
		uint32_t resv;
		uint_t i;

		bcopy((char *)node + rmr[2] + d * IORT_RMR_DESC_SIZE, desc,
		    sizeof (desc));
		bcopy((char *)node + rmr[2] + d * IORT_RMR_DESC_SIZE +
		    sizeof (desc), &resv, sizeof (resv));
		if (resv != 0 || desc[1] == 0 ||
		    ((desc[0] | desc[1]) & (IORT_RMR_ALIGN - 1)) != 0 ||
		    desc[1] > UINT64_MAX - desc[0]) {
			goto bad;
		}

		for (i = n; i > 0 && r[i - 1].airm_base > desc[0]; i--)
			r[i] = r[i - 1];
		r[i].airm_base = desc[0];
		r[i].airm_len = desc[1];
		n++;
	}

	for (uint_t i = 1; i < n; i++) {
		uint64_t end = r[m].airm_base + r[m].airm_len;

		if (r[i].airm_base < end)
			goto bad;
		if (r[i].airm_base == end)
			r[m].airm_len += r[i].airm_len;
		else
			r[++m] = r[i];
	}

	st->ais_nrmr = m + 1;
	st->ais_rmr = kmem_alloc(st->ais_nrmr * sizeof (*r), KM_SLEEP);
	bcopy(r, st->ais_rmr, st->ais_nrmr * sizeof (*r));
	kmem_free(r, rmr[1] * sizeof (*r));
	return (B_TRUE);

bad:
	kmem_free(r, rmr[1] * sizeof (*r));
	return (B_FALSE);
}

static void
iort_smmu_add_streams(ACPI_TABLE_IORT *iort, ACPI_IORT_NODE *node,
    uint32_t offset)
{
	ACPI_IORT_ID_MAPPING *map;
	acpidev_iort_stream_type_t type;
	uint32_t segment = 0;
	boolean_t ats = B_FALSE;

	switch (node->Type) {
	case ACPI_IORT_NODE_PCI_ROOT_COMPLEX:
		type = ACPIDEV_IORT_STREAM_PCI;
		break;
	case ACPI_IORT_NODE_NAMED_COMPONENT:
		type = ACPIDEV_IORT_STREAM_NAMED;
		break;
	case IORT_NODE_RMR:
		type = ACPIDEV_IORT_STREAM_RMR;
		break;
	default:
		return;
	}

	if (node->MappingCount == 0)
		return;

	if (!acpidev_iort_mappings_ok(iort, node) || !iort_payload_ok(node)) {
		cmn_err(CE_WARN, "acpidev: IORT node at offset 0x%x has "
		    "invalid ID mappings", offset);
		iort_smmu_bad = B_TRUE;
		return;
	}

	if (type == ACPIDEV_IORT_STREAM_PCI) {
		ACPI_IORT_ROOT_COMPLEX *rc =
		    (ACPI_IORT_ROOT_COMPLEX *)node->NodeData;

		segment = rc->PciSegmentNumber;
		ats = (rc->AtsAttribute & ACPI_IORT_ATS_SUPPORTED) != 0;
	}

	map = (ACPI_IORT_ID_MAPPING *)((uintptr_t)node + node->MappingOffset);

	for (uint32_t i = 0; i < node->MappingCount; i++, map++) {
		acpidev_iort_smmu_t *smmu;
		acpidev_iort_stream_t *st;
		boolean_t single =
		    (map->Flags & ACPI_IORT_ID_SINGLE_MAPPING) != 0;
		uint32_t in_first = 0, in_count = 0, count = 0;

		if (++iort_smmu_nmappings > IORT_SMMU_MAXMAPPINGS) {
			iort_smmu_bad = B_TRUE;
			return;
		}

		if ((smmu = iort_smmu_find(map->OutputReference)) == NULL) {
			if (!iort_is_node(iort, map->OutputReference)) {
				cmn_err(CE_WARN, "acpidev: IORT node at "
				    "offset 0x%x: ID mapping %u refers to no "
				    "node", offset, i);
				iort_smmu_bad = B_TRUE;
				return;
			}
			continue;
		}

		/*
		 * A single mapping has one output ID.  From a root complex
		 * it covers every requester ID.  The input base of a
		 * reserved memory range mapping has no meaning.
		 */
		if (type == ACPIDEV_IORT_STREAM_PCI && single) {
			in_count = IORT_PCI_RID_MAX;
		} else if (!single) {
			count = in_count = map->IdCount;
			if (type != ACPIDEV_IORT_STREAM_RMR)
				in_first = map->InputBase;
		}

		if (in_count > UINT32_MAX - in_first ||
		    count > UINT32_MAX - map->OutputBase ||
		    (type == ACPIDEV_IORT_STREAM_PCI &&
		    in_first > IORT_PCI_RID_MAX) ||
		    iort_smmu_nstreams >= IORT_SMMU_MAXSTREAMS) {
			cmn_err(CE_WARN, "acpidev: IORT node at offset 0x%x: "
			    "ID mapping %u is out of range", offset, i);
			iort_smmu_bad = B_TRUE;
			return;
		}

		if (type == ACPIDEV_IORT_STREAM_PCI) {
			in_count = MIN(in_count, IORT_PCI_RID_MAX - in_first);
			if (!single)
				count = in_count;

			if (iort_pci_routed(segment, in_first,
			    in_first + in_count)) {
				cmn_err(CE_WARN, "acpidev: IORT root complex "
				    "at offset 0x%x: ID mapping %u repeats "
				    "requester IDs of segment 0x%x", offset, i,
				    segment);
				iort_smmu_bad = B_TRUE;
				return;
			}
		}

		st = kmem_zalloc(sizeof (*st), KM_SLEEP);
		if (type == ACPIDEV_IORT_STREAM_RMR &&
		    !iort_rmr_ranges(node, st)) {
			cmn_err(CE_WARN, "acpidev: IORT node at offset 0x%x "
			    "has an invalid reserved memory range", offset);
			kmem_free(st, sizeof (*st));
			iort_smmu_bad = B_TRUE;
			return;
		}
		st->ais_type = type;
		st->ais_single = single;
		st->ais_ats = ats;
		st->ais_segment = segment;
		st->ais_in_first = in_first;
		st->ais_in_last = in_first + in_count;
		st->ais_sid_first = map->OutputBase;
		st->ais_sid_last = map->OutputBase + count;
		st->ais_next = smmu->aiu_streams;
		smmu->aiu_streams = st;
		iort_smmu_nstreams++;
	}
}

static void
iort_smmu_create_node(acpidev_iort_smmu_t *smmu)
{
	dev_info_t *dip = NULL;
	char *compatible[] = { "arm,smmu-v3" };
	struct regspec rs;

	ndi_devi_alloc_sleep(ddi_root_node(), "iommu",
	    (pnode_t)DEVI_SID_NODEID, &dip);

	if (ndi_prop_update_string_array(DDI_DEV_T_NONE, dip,
	    OBP_COMPATIBLE, compatible, 1) != DDI_PROP_SUCCESS ||
	    e_ddi_prop_update_int(DDI_DEV_T_NONE, dip,
	    DDI_NO_AUTODETACH, 1) != DDI_PROP_SUCCESS) {
		goto fail;
	}

	rs.regspec_bustype = 0;
	rs.regspec_addr = smmu->aiu_base;
	rs.regspec_size = IORT_SMMU_V3_REGSIZE;
	if (ACPI_FAILURE(acpidev_set_mmio_regs(dip, &rs, 1)))
		goto fail;

	/*
	 * The IORT does not describe the trigger mode.  The wired interrupt
	 * outputs of an SMMUv3 are edge-triggered (IHI 0070, 3.18).
	 */
	if (smmu->aiu_wired) {
		const struct acpidev_gic_interrupt irqs[] = {
			{ smmu->aiu_event_gsiv, AGIF_EDGE },
			{ smmu->aiu_gerr_gsiv, AGIF_EDGE }
		};

		if (ACPI_FAILURE(acpidev_set_gsiv_interrupts(dip, irqs,
		    ARRAY_SIZE(irqs)))) {
			goto fail;
		}
	}

	if (ndi_devi_bind_driver(dip, 0) != NDI_SUCCESS)
		goto fail;

	smmu->aiu_dip = dip;
	return;

fail:
	cmn_err(CE_WARN, "acpidev: failed to create a device node for the "
	    "SMMUv3 at 0x%" PRIx64, smmu->aiu_base);
	(void) ndi_devi_offline(dip, NDI_DEVI_REMOVE);
}

void
acpidev_iort_smmu_init(ACPI_TABLE_IORT *iort)
{
	acpidev_iort_smmu_t *smmu;

	/*
	 * A partial walk would lose streams, and the devices behind them
	 * would stop working once the SMMU is enabled.
	 */
	if (iort->NodeCount > IORT_SMMU_MAXNODES ||
	    !iort_walk_nodes(iort, NULL)) {
		cmn_err(CE_WARN, "acpidev: malformed IORT; ignoring its "
		    "SMMUv3 nodes");
		return;
	}

	(void) iort_walk_nodes(iort, iort_smmu_add);
	(void) iort_walk_nodes(iort, iort_smmu_add_streams);

	if (iort_smmu_bad) {
		cmn_err(CE_WARN, "acpidev: ignoring the SMMUv3 nodes of the "
		    "IORT");
		acpidev_iort_smmu_fini();
		return;
	}

	for (smmu = iort_smmu_list; smmu != NULL; smmu = smmu->aiu_next)
		iort_smmu_create_node(smmu);
}

void
acpidev_iort_smmu_fini(void)
{
	acpidev_iort_smmu_t *smmu;
	acpidev_iort_stream_t *st;

	while ((smmu = iort_smmu_list) != NULL) {
		iort_smmu_list = smmu->aiu_next;

		while ((st = smmu->aiu_streams) != NULL) {
			smmu->aiu_streams = st->ais_next;
			if (st->ais_rmr != NULL) {
				kmem_free(st->ais_rmr,
				    st->ais_nrmr * sizeof (acpidev_iort_rmr_t));
			}
			kmem_free(st, sizeof (*st));
		}
		kmem_free(smmu, sizeof (*smmu));
	}
	iort_smmu_nstreams = 0;
	iort_smmu_nmappings = 0;
	iort_smmu_bad = B_FALSE;
}

const acpidev_iort_smmu_t *
acpidev_iort_smmu_lookup(dev_info_t *dip)
{
	acpidev_iort_smmu_t *smmu;

	for (smmu = iort_smmu_list; smmu != NULL; smmu = smmu->aiu_next) {
		if (smmu->aiu_dip == dip)
			return (smmu);
	}

	return (NULL);
}

boolean_t
acpidev_iort_pci_stream(uint32_t segment, uint16_t rid, dev_info_t **dipp,
    uint32_t *sidp)
{
	acpidev_iort_smmu_t *smmu;
	acpidev_iort_stream_t *st;

	for (smmu = iort_smmu_list; smmu != NULL; smmu = smmu->aiu_next) {
		for (st = smmu->aiu_streams; st != NULL; st = st->ais_next) {
			if (st->ais_type != ACPIDEV_IORT_STREAM_PCI ||
			    st->ais_segment != segment ||
			    rid < st->ais_in_first || rid > st->ais_in_last) {
				continue;
			}

			if (smmu->aiu_dip == NULL)
				return (B_FALSE);

			*dipp = smmu->aiu_dip;
			*sidp = st->ais_sid_first +
			    (st->ais_single ? 0 : rid - st->ais_in_first);
			return (B_TRUE);
		}
	}

	return (B_FALSE);
}
