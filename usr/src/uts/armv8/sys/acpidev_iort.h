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
 * Copyright 2026 Michael van der Westhuizen
 */

#ifndef _SYS_ACPIDEV_IORT_H
#define	_SYS_ACPIDEV_IORT_H

#include <sys/types.h>
#include <sys/dditypes.h>
#include <sys/acpi/acpi.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Per-root-complex IORT result.  Populated by acpidev_iort_init().
 * Consumed by acpidev_mcfg.c when creating PCIe root complex nodes.
 */
typedef struct acpidev_iort_map {
	uint32_t	aim_rid_base;
	uint32_t	aim_rid_count;
	uint32_t	aim_devid_base;
	uint32_t	aim_its_trid;
} acpidev_iort_map_t;

typedef struct acpidev_iort_rc {
	uint32_t		air_segment;
	boolean_t		air_coherent;
	boolean_t		air_simple;	/* single ITS, identity */
	boolean_t		air_v2m;	/* use v2m round-robin */
	uint32_t		air_its_trid;	/* valid when air_simple */
	uint32_t		air_nmaps;
	acpidev_iort_map_t	*air_maps;
	struct acpidev_iort_rc	*air_next;
} acpidev_iort_rc_t;

typedef enum acpidev_iort_stream_type {
	ACPIDEV_IORT_STREAM_PCI,
	ACPIDEV_IORT_STREAM_NAMED,
	ACPIDEV_IORT_STREAM_RMR
} acpidev_iort_stream_type_t;

/*
 * A reserved memory range: memory that the firmware's use of a device
 * needs to stay mapped 1:1 for the streams of its node.
 */
typedef struct acpidev_iort_rmr {
	uint64_t			airm_base;
	uint64_t			airm_len;
} acpidev_iort_rmr_t;

/*
 * A range of StreamIDs that the IORT routes to one SMMUv3.  For a PCI
 * range, ais_in_first is the requester ID that maps to ais_sid_first and
 * ais_in_last the last requester ID covered; if ais_single is set they all
 * map to ais_sid_first.  ais_ats is the ATS attribute of the root complex.
 * A reserved memory range node has its merged ranges in ais_rmr and its
 * node flags in ais_rmr_flags.
 */
typedef struct acpidev_iort_stream {
	acpidev_iort_stream_type_t	ais_type;
	boolean_t			ais_single;
	boolean_t			ais_ats;
	uint32_t			ais_segment;
	uint32_t			ais_in_first;
	uint32_t			ais_in_last;
	uint32_t			ais_sid_first;
	uint32_t			ais_sid_last;
	uint32_t			ais_rmr_flags;
	uint_t				ais_nrmr;
	acpidev_iort_rmr_t		*ais_rmr;
	struct acpidev_iort_stream	*ais_next;
} acpidev_iort_stream_t;

typedef struct acpidev_iort_smmu {
	uint32_t			aiu_offset;	/* of the IORT node */
	uint64_t			aiu_base;
	boolean_t			aiu_cohacc;	/* COHACC override */
	boolean_t			aiu_wired;	/* has both GSIVs */
	uint32_t			aiu_event_gsiv;
	uint32_t			aiu_gerr_gsiv;
	dev_info_t			*aiu_dip;
	acpidev_iort_stream_t		*aiu_streams;
	struct acpidev_iort_smmu	*aiu_next;
} acpidev_iort_smmu_t;

extern ACPI_STATUS acpidev_iort_init(void);
extern void acpidev_iort_fini(void);
extern acpidev_iort_rc_t *acpidev_iort_lookup_rc(uint32_t segment);

extern ACPI_IORT_NODE *acpidev_iort_node_at(ACPI_TABLE_IORT *, uint32_t);
extern boolean_t acpidev_iort_node_len_ok(ACPI_TABLE_IORT *, ACPI_IORT_NODE *,
    uint32_t);
extern boolean_t acpidev_iort_mappings_ok(ACPI_TABLE_IORT *, ACPI_IORT_NODE *);

extern void acpidev_iort_smmu_init(ACPI_TABLE_IORT *);
extern void acpidev_iort_smmu_fini(void);
extern const acpidev_iort_smmu_t *acpidev_iort_smmu_lookup(dev_info_t *);
extern boolean_t acpidev_iort_pci_stream(uint32_t, uint16_t, dev_info_t **,
    uint32_t *);

#ifdef __cplusplus
}
#endif

#endif /* _SYS_ACPIDEV_IORT_H */
