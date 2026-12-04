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

#ifndef _SYS_SMMU_H
#define	_SYS_SMMU_H

/*
 * Kernel interface to the Arm SMMUv3 driver.
 */

#include <sys/types.h>
#include <sys/dditypes.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct smmu smmu_t;

/*
 * SMMU_STREAM_INVALID is a stream without a valid stream table entry: its
 * transactions are terminated and reported.  SMMU_STREAM_TRANSLATE is a
 * stream attached to a translation domain.  SMMU_STREAM_ABORT terminates
 * them without a report.
 */
typedef enum smmu_stream_state {
	SMMU_STREAM_INVALID,
	SMMU_STREAM_ABORT,
	SMMU_STREAM_BYPASS,
	SMMU_STREAM_TRANSLATE
} smmu_stream_state_t;

extern int smmu_pci_lookup(uint32_t, uint8_t, uint8_t, uint8_t, smmu_t **,
    uint32_t *);
extern int smmu_stream_get(smmu_t *, uint32_t, smmu_stream_state_t *);
extern int smmu_stream_set(smmu_t *, uint32_t, smmu_stream_state_t);
extern boolean_t smmu_dip_translated(dev_info_t *);

#ifdef __cplusplus
}
#endif

#endif /* _SYS_SMMU_H */
