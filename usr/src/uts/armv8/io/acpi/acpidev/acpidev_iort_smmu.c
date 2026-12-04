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
 * Copyright 2026 Nick Wilkens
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
#include <sys/machparam.h>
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

/* Register pages 0 and 1 (IHI 0070, 6.1). */
#define	IORT_SMMU_V3_REGSIZE	0x20000

#define	IORT_PCI_RID_MAX	0xffff

typedef void (*iort_node_cb_t)(ACPI_TABLE_IORT *, ACPI_IORT_NODE *, uint32_t);

static acpidev_iort_smmu_t *iort_smmu_list = NULL;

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

static void
iort_walk_nodes(ACPI_TABLE_IORT *iort, iort_node_cb_t cb)
{
	uint32_t offset = iort->NodeOffset;

	for (uint32_t i = 0; i < iort->NodeCount; i++) {
		ACPI_IORT_NODE *node = acpidev_iort_node_at(iort, offset);

		if (node == NULL || !acpidev_iort_node_len_ok(iort, node,
		    sizeof (ACPI_IORT_NODE))) {
			return;
		}

		cb(iort, node, offset);
		offset += node->Length;
	}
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

	if (v3->BaseAddress == 0 ||
	    (v3->BaseAddress & MMU_PAGEOFFSET) != 0 ||
	    v3->BaseAddress > UINT64_MAX - IORT_SMMU_V3_REGSIZE) {
		cmn_err(CE_WARN, "acpidev: IORT SMMUv3 node at offset 0x%x "
		    "has invalid base address 0x%" PRIx64, offset,
		    v3->BaseAddress);
		return;
	}

	for (smmu = iort_smmu_list; smmu != NULL; smmu = smmu->aiu_next) {
		if (smmu->aiu_base == v3->BaseAddress) {
			cmn_err(CE_WARN, "acpidev: IORT SMMUv3 node at offset "
			    "0x%x repeats base address 0x%" PRIx64, offset,
			    v3->BaseAddress);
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

static void
iort_smmu_add_streams(ACPI_TABLE_IORT *iort, ACPI_IORT_NODE *node,
    uint32_t offset)
{
	ACPI_IORT_ID_MAPPING *map;
	acpidev_iort_stream_type_t type;
	uint32_t segment = 0;

	switch (node->Type) {
	case ACPI_IORT_NODE_PCI_ROOT_COMPLEX: {
		ACPI_IORT_ROOT_COMPLEX *rc;

		if (!acpidev_iort_node_len_ok(iort, node,
		    offsetof(ACPI_IORT_NODE, NodeData) +
		    sizeof (ACPI_IORT_ROOT_COMPLEX))) {
			return;
		}
		rc = (ACPI_IORT_ROOT_COMPLEX *)node->NodeData;
		segment = rc->PciSegmentNumber;
		type = ACPIDEV_IORT_STREAM_PCI;
		break;
	}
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

	if (!acpidev_iort_mappings_ok(iort, node)) {
		cmn_err(CE_WARN, "acpidev: IORT node at offset 0x%x has "
		    "invalid ID mappings", offset);
		return;
	}

	map = (ACPI_IORT_ID_MAPPING *)((uintptr_t)node + node->MappingOffset);

	for (uint32_t i = 0; i < node->MappingCount; i++, map++) {
		acpidev_iort_smmu_t *smmu;
		acpidev_iort_stream_t *st;
		uint32_t in_first, count;

		if ((smmu = iort_smmu_find(map->OutputReference)) == NULL)
			continue;

		if (map->Flags & ACPI_IORT_ID_SINGLE_MAPPING) {
			in_first = 0;
			count = 0;
		} else {
			in_first = map->InputBase;
			count = map->IdCount;
		}

		if (type == ACPIDEV_IORT_STREAM_PCI) {
			if ((map->Flags & ACPI_IORT_ID_SINGLE_MAPPING) ||
			    in_first > IORT_PCI_RID_MAX) {
				cmn_err(CE_WARN, "acpidev: IORT root complex "
				    "at offset 0x%x: ID mapping %u is not a "
				    "requester ID range", offset, i);
				continue;
			}
			count = MIN(count, IORT_PCI_RID_MAX - in_first);
		}

		if (count > UINT32_MAX - in_first ||
		    count > UINT32_MAX - map->OutputBase) {
			cmn_err(CE_WARN, "acpidev: IORT node at offset 0x%x: "
			    "ID mapping %u overflows", offset, i);
			continue;
		}

		st = kmem_zalloc(sizeof (*st), KM_SLEEP);
		st->ais_type = type;
		st->ais_segment = segment;
		st->ais_in_first = in_first;
		st->ais_sid_first = map->OutputBase;
		st->ais_sid_last = map->OutputBase + count;
		st->ais_next = smmu->aiu_streams;
		smmu->aiu_streams = st;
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

	iort_walk_nodes(iort, iort_smmu_add);
	iort_walk_nodes(iort, iort_smmu_add_streams);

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
			kmem_free(st, sizeof (*st));
		}
		kmem_free(smmu, sizeof (*smmu));
	}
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
			    rid < st->ais_in_first ||
			    rid - st->ais_in_first >
			    st->ais_sid_last - st->ais_sid_first) {
				continue;
			}

			if (smmu->aiu_dip == NULL)
				return (B_FALSE);

			*dipp = smmu->aiu_dip;
			*sidp = st->ais_sid_first + (rid - st->ais_in_first);
			return (B_TRUE);
		}
	}

	return (B_FALSE);
}
