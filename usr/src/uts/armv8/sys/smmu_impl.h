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

#ifndef _SYS_SMMU_IMPL_H
#define	_SYS_SMMU_IMPL_H

#include <sys/types.h>
#include <sys/ksynch.h>
#include <sys/list.h>
#include <sys/sunddi.h>
#include <sys/acpidev_iort.h>
#include <sys/smmu.h>
#include <sys/smmu_reg.h>

#ifdef __cplusplus
extern "C" {
#endif

/* StreamID bits resolved by a second-level stream table. */
#define	SMMU_STRTAB_SPLIT		8
/* Largest tables the driver will allocate, as StreamID bits. */
#define	SMMU_STRTAB_LINEAR_MAXBITS	16
#define	SMMU_STRTAB_2LVL_MAXBITS	25
/* Most second-level tables (128MB) and most IORT stream IDs accepted. */
#define	SMMU_STRTAB_MAXL2		8192
#define	SMMU_STRTAB_MAXSTREAMS		(1ULL << 21)

#define	SMMU_CMDQ_MAXLOG2		8
#define	SMMU_EVTQ_MAXLOG2		8

/* Bound on every wait for the hardware. */
#define	SMMU_TIMEOUT_US			1000000
#define	SMMU_POLL_US			10

/* An ATS invalidation may take a device 60 seconds, and more with retries. */
#define	SMMU_ATC_TIMEOUT_US		(90ULL * 1000000)

/* Command queue errors remembered until their batches collect them. */
#define	SMMU_CMDQ_NERR			8

/* Most commands smmu_cmd_tlbi() produces. */
#define	SMMU_TLBI_MAXCMDS		32

/* Events handled in one pass of the event queue. */
#define	SMMU_EVTQ_BUDGET		64

/* At most SMMU_LOG_BURST messages of a kind per SMMU_LOG_INTERVAL seconds. */
#define	SMMU_LOG_BURST			8
#define	SMMU_LOG_INTERVAL		10

typedef struct smmu_dma {
	ddi_dma_handle_t	sd_dmah;
	ddi_acc_handle_t	sd_acch;
	caddr_t			sd_va;
	uint64_t		sd_pa;
} smmu_dma_t;

typedef struct smmu_cmd {
	uint64_t		scm_w[SMMU_CMD_WORDS];
} smmu_cmd_t;

typedef enum smmu_cmd_flags {
	SMMU_CMDF_SLEEP		= 1 << 0,
	SMMU_CMDF_ATC		= 1 << 1
} smmu_cmd_flags_t;

typedef struct smmu_cmd_err {
	uint64_t		sce_pos;
	uint_t			sce_code;
} smmu_cmd_err_t;

typedef struct smmu_queue {
	smmu_dma_t		sq_dma;
	uint_t			sq_log2;
	uint32_t		sq_prod;
	uint32_t		sq_cons;
} smmu_queue_t;

#define	SMMU_Q_NENT(q)		(1U << (q)->sq_log2)
#define	SMMU_Q_IDX(q, p)	((p) & (SMMU_Q_NENT(q) - 1))
/* The index and the wrap bit above it. */
#define	SMMU_Q_PTR(q, p)	((p) & ((SMMU_Q_NENT(q) << 1) - 1))

/* A range of StreamIDs, inclusive. */
typedef struct smmu_range {
	uint32_t		sr_first;
	uint32_t		sr_last;
} smmu_range_t;

typedef struct smmu_ratelimit {
	clock_t			srl_start;
	uint_t			srl_logged;
	uint64_t		srl_dropped;
} smmu_ratelimit_t;

typedef enum smmu_flags {
	SMMU_F_COHERENT		= 1 << 0,
	SMMU_F_STRTAB_2LVL	= 1 << 1,
	SMMU_F_INTR_ALLOC	= 1 << 2,
	SMMU_F_ENABLED		= 1 << 3
} smmu_flags_t;

#define	SMMU_NINTR		2
#define	SMMU_INTR_EVTQ		0
#define	SMMU_INTR_GERR		1

struct smmu {
	list_node_t		smmu_node;
	dev_info_t		*smmu_dip;
	const acpidev_iort_smmu_t *smmu_iort;
	ddi_acc_handle_t	smmu_regh;
	caddr_t			smmu_regs;
	smmu_flags_t		smmu_flags;

	uint32_t		smmu_idr0;
	uint32_t		smmu_idr1;
	uint32_t		smmu_idr3;
	uint32_t		smmu_idr5;
	uint_t			smmu_sid_bits;
	uint_t			smmu_oas;
	uint32_t		smmu_fw_cr0;
	uint32_t		smmu_fw_gbpa;
	uint32_t		smmu_cr0;
	boolean_t		smmu_wedged;
	uint64_t		smmu_ste1;

	ddi_intr_handle_t	smmu_intr[SMMU_NINTR];
	uint_t			smmu_nintr_added;

	kmutex_t		smmu_strtab_lock;
	smmu_range_t		*smmu_ranges;
	uint_t			smmu_nranges;
	smmu_dma_t		smmu_strtab;
	uint_t			smmu_strtab_log2;
	uint32_t		smmu_nl2;
	uint32_t		smmu_nl2_alloc;
	smmu_dma_t		*smmu_l2;
	uint64_t		smmu_nbypass;

	kmutex_t		smmu_cmdq_lock;
	smmu_queue_t		smmu_cmdq;
	uint64_t		smmu_cmdq_issued;
	uint64_t		smmu_cmdq_done;
	smmu_cmd_err_t		smmu_cmdq_err[SMMU_CMDQ_NERR];
	uint_t			smmu_cmdq_nerr;
	uint64_t		smmu_cmdq_errors;

	kmutex_t		smmu_gerr_lock;
	boolean_t		smmu_failed;
	smmu_ratelimit_t	smmu_gerr_rl;
	uint64_t		smmu_gerrors;

	kmutex_t		smmu_evtq_lock;
	smmu_queue_t		smmu_evtq;
	smmu_ratelimit_t	smmu_evtq_rl;
	timeout_id_t		smmu_evtq_tid;
	clock_t			smmu_evtq_last;
	uint32_t		smmu_evtq_ovack;
	volatile uint_t		smmu_evtq_abt;
	uint64_t		smmu_evtq_discards;
	uint64_t		smmu_evtq_overflows;
	uint64_t		smmu_events;
};

extern uint32_t smmu_read32(smmu_t *, uint32_t);
extern void smmu_write32(smmu_t *, uint32_t, uint32_t);
extern void smmu_write64(smmu_t *, uint32_t, uint64_t);
extern int smmu_dma_alloc(smmu_t *, size_t, size_t, smmu_dma_t *);
extern void smmu_dma_free(smmu_dma_t *);

extern int smmu_queues_alloc(smmu_t *);
extern void smmu_queues_free(smmu_t *);
extern int smmu_cmdq_issue(smmu_t *, uint64_t, uint64_t);
extern int smmu_cmdq_submit(smmu_t *, const smmu_cmd_t *, uint_t,
    smmu_cmd_flags_t);
extern uint_t smmu_cmd_tlbi(smmu_t *, uint16_t, uint64_t, uint64_t,
    smmu_cmd_t *);
extern uint_t smmu_evtq_intr(caddr_t, caddr_t);
extern uint_t smmu_gerr_intr(caddr_t, caddr_t);
extern uint32_t smmu_gerr_clear(smmu_t *);
extern void smmu_set_failed(smmu_t *);
extern boolean_t smmu_has_failed(smmu_t *);

extern int smmu_strtab_alloc(smmu_t *);
extern void smmu_strtab_free(smmu_t *);
extern boolean_t smmu_sid_mapped(smmu_t *, uint32_t);

#ifdef __cplusplus
}
#endif

#endif /* _SYS_SMMU_IMPL_H */
