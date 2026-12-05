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

#ifndef _SYS_SMMU_IMPL_H
#define	_SYS_SMMU_IMPL_H

#include <sys/types.h>
#include <asm/controlregs.h>
#include <sys/avl.h>
#include <sys/id_space.h>
#include <sys/ksynch.h>
#include <sys/list.h>
#include <sys/sunddi.h>
#include <sys/vmem.h>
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

/* A batch of commands that a thread is waiting for, by position. */
typedef struct smmu_batch {
	list_node_t		sb_node;
	uint64_t		sb_start;
	uint64_t		sb_end;
	uint_t			sb_err;
} smmu_batch_t;

/*
 * Stores to tables and queues have to reach memory before the register
 * write or command that makes the SMMU read them (IHI 0070, 3.21.3).
 */
#define	smmu_sync_stores()	dsb(sy)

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

/*
 * Stage 1 translation tables: 4KB granule, TTB0 only, 39 bit input
 * addresses (T0SZ 25), so three levels, numbered 1 to 3 as the
 * architecture does.
 */
#define	SMMU_PT_T0SZ		25
#define	SMMU_PT_IAS		39
#define	SMMU_PT_NENT		512
#define	SMMU_PT_PAGESIZE	0x1000ULL
#define	SMMU_PT_PAGEMASK	(SMMU_PT_PAGESIZE - 1)
#define	SMMU_PT_BLOCKSIZE	0x200000ULL

typedef enum smmu_prot {
	SMMU_PROT_READ		= 1 << 0,
	SMMU_PROT_WRITE		= 1 << 1,
	SMMU_PROT_DEVICE	= 1 << 2,	/* device memory attributes */
	SMMU_PROT_BLOCK		= 1 << 3,	/* 2MB blocks where aligned */
	SMMU_PROT_NOSLEEP	= 1 << 4	/* the caller cannot block */
} smmu_prot_t;

/*
 * One table and its software shadow.  spp_used has a bit for each entry
 * that is in use and spp_child the table that a table entry points to, so
 * that no walk depends on what is read back from the table.
 */
typedef struct smmu_ptp {
	smmu_dma_t		spp_dma;
	uint64_t		spp_used[SMMU_PT_NENT / 64];
	struct smmu_ptp		**spp_child;
	struct smmu_ptp		*spp_next;
} smmu_ptp_t;

/* Tables kept ready for mappings made by callers that cannot block. */
#define	SMMU_PT_NSPARE		8

typedef struct smmu_pt {
	smmu_t			*spt_sc;
	kmutex_t		*spt_lock;
	smmu_ptp_t		*spt_root;
	uint_t			spt_ntables;
	uint_t			spt_maxtables;
	boolean_t		spt_nosleep;
	smmu_ptp_t		*spt_spare;
	uint_t			spt_nspare;
} smmu_pt_t;

/* The most that one mapping can cover. */
#define	SMMU_DOM_MAXBIND	(1ULL << 32)
/* The least that the limits on a domain's mappings and tables can be. */
#define	SMMU_DOM_MINMAPS	65536
#define	SMMU_DOM_MAXTABLES	4096
/* Ranges of I/O addresses that one domain can allocate from. */
#define	SMMU_DOM_MAXSPANS	2
/* Streams with ATS on that one domain can have. */
#define	SMMU_DOM_MAXATS		8

typedef struct smmu_map {
	avl_node_t		sm_node;
	list_node_t		sm_lnode;
	uint64_t		sm_iova;	/* of the first page */
	uint64_t		sm_len;		/* in whole pages */
	uint64_t		sm_off;		/* as the caller mapped it */
	uint64_t		sm_reqlen;
	uint64_t		sm_guard;	/* unmapped, after sm_len */
	boolean_t		sm_unmapped;
} smmu_map_t;

typedef struct smmu_span {
	uint64_t		ss_base;
	uint64_t		ss_len;
} smmu_span_t;

/*
 * Constraints on an I/O address, as a DMA attribute structure has them.
 * Zero means no constraint; sir_maxaddr is the last address allowed.
 */
typedef struct smmu_iova_req {
	uint64_t		sir_align;
	uint64_t		sir_nocross;
	uint64_t		sir_minaddr;
	uint64_t		sir_maxaddr;
} smmu_iova_req_t;

typedef struct smmu_domain {
	smmu_t			*sd_sc;
	kmutex_t		sd_lock;
	kcondvar_t		sd_cv;
	uint_t			sd_refs;
	boolean_t		sd_dying;
	uint16_t		sd_asid;
	smmu_dma_t		sd_cd;
	smmu_pt_t		sd_pt;
	vmem_t			*sd_arena;
	smmu_span_t		sd_span[SMMU_DOM_MAXSPANS];
	uint_t			sd_nspans;
	avl_tree_t		sd_maps;
	list_t			sd_resv;
	uint_t			sd_nstreams;
	uint_t			sd_nats;
	uint32_t		sd_ats[SMMU_DOM_MAXATS];
	uint64_t		sd_nmaps;
	uint64_t		sd_mapped;
	uint64_t		sd_maxmaps;
	uint64_t		sd_maxbytes;
	uint64_t		sd_peak;
	uint64_t		sd_nbinds;
	uint64_t		sd_nunbinds;
	uint64_t		sd_ninval;
	hrtime_t		sd_inval_max;
} smmu_domain_t;

/*
 * A stream that is, or was to be, translated.  sa_dom is NULL if its domain
 * could not be set up.  A quarantined stream aborts and takes no more
 * binds.  sa_rcdip, sa_bdf and sa_atscap locate the ATS capability of a
 * function that has ATS on.  Attachments are never freed.
 */
typedef struct smmu_attach {
	avl_node_t		sa_node;
	smmu_t			*sa_sc;
	uint32_t		sa_sid;
	boolean_t		sa_ats;
	volatile boolean_t	sa_quarantined;
	smmu_domain_t		*sa_dom;
	dev_info_t		*sa_rcdip;
	uint16_t		sa_bdf;
	uint16_t		sa_atscap;
} smmu_attach_t;

/* Event counts for the first streams that raise events. */
#define	SMMU_NFAULTS		8

typedef struct smmu_fault {
	uint32_t		sf_sid;
	uint64_t		sf_count;
	uint64_t		sf_reported;
} smmu_fault_t;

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
	volatile boolean_t	smmu_quiesced;
	boolean_t		smmu_reset_done;
	uint_t			smmu_pa_bits;
	uint64_t		smmu_ste1;

	ddi_intr_handle_t	smmu_intr[SMMU_NINTR];
	uint_t			smmu_nintr_added;

	kmutex_t		smmu_strtab_lock;
	avl_tree_t		smmu_attached;
	smmu_range_t		*smmu_ranges;
	uint_t			smmu_nranges;
	smmu_dma_t		smmu_strtab;
	uint_t			smmu_strtab_log2;
	uint32_t		smmu_nl2;
	uint32_t		smmu_nl2_alloc;
	smmu_dma_t		*smmu_l2;
	uint64_t		smmu_nbypass;

	id_space_t		*smmu_asids;

	kmutex_t		smmu_cmdq_lock;
	smmu_queue_t		smmu_cmdq;
	uint64_t		smmu_cmdq_issued;
	uint64_t		smmu_cmdq_done;
	uint64_t		smmu_cmdq_atc_end;
	list_t			smmu_cmdq_batches;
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
	smmu_fault_t		smmu_faults[SMMU_NFAULTS];
};

extern uint32_t smmu_read32(smmu_t *, uint32_t);
extern void smmu_write32(smmu_t *, uint32_t, uint32_t);
extern void smmu_write64(smmu_t *, uint32_t, uint64_t);
extern int smmu_wait32(smmu_t *, uint32_t, uint32_t, uint32_t);
extern int smmu_dma_alloc(smmu_t *, size_t, size_t, smmu_dma_t *);
extern int smmu_dma_alloc_flags(smmu_t *, size_t, size_t, smmu_dma_t *,
    boolean_t);
extern void smmu_dma_free(smmu_dma_t *);

extern int smmu_bringup(smmu_t *);
extern int smmu_quiesce(smmu_t *);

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

extern int smmu_pt_init(smmu_t *, smmu_pt_t *, kmutex_t *);
extern void smmu_pt_fini(smmu_pt_t *);
extern void smmu_pt_reserve(smmu_pt_t *);
extern int smmu_pt_map(smmu_pt_t *, uint64_t, uint64_t, uint64_t,
    smmu_prot_t);
extern int smmu_pt_unmap(smmu_pt_t *, uint64_t, uint64_t);
extern boolean_t smmu_pt_lookup(smmu_pt_t *, uint64_t, uint64_t *,
    smmu_prot_t *);

extern int smmu_dom_create(smmu_t *, uint64_t, uint64_t, smmu_domain_t **);
extern int smmu_dom_add_span(smmu_domain_t *, uint64_t, uint64_t);
extern int smmu_dom_destroy(smmu_domain_t *);
extern int smmu_dom_reserve(smmu_domain_t *, uint64_t, uint64_t);
extern int smmu_dom_map_identity(smmu_domain_t *, uint64_t, uint64_t,
    smmu_prot_t);
extern int smmu_dom_map(smmu_domain_t *, uint64_t, uint64_t, smmu_prot_t,
    const smmu_iova_req_t *, uint64_t *);
extern int smmu_dom_map_cookies(smmu_domain_t *, const ddi_dma_cookie_t *,
    uint_t, uint64_t, smmu_prot_t, const smmu_iova_req_t *, uint64_t *);
extern int smmu_dom_unmap(smmu_domain_t *, uint64_t, uint64_t, boolean_t);
extern int smmu_dom_stream_hold(smmu_domain_t *, uint32_t, boolean_t);
extern int smmu_atc_invalidate(smmu_t *, const uint32_t *, uint_t, uint64_t,
    uint64_t, smmu_cmd_flags_t);
extern int smmu_stream_attach(smmu_t *, uint32_t, smmu_domain_t *,
    boolean_t, smmu_attach_t **);
extern void smmu_stream_fail(smmu_t *, uint32_t);
extern void smmu_stream_quarantine(smmu_attach_t *);
extern void smmu_dev_parse(void);
extern boolean_t smmu_dev_config_ok(void);
extern boolean_t smmu_dev_selected(uint32_t, uint16_t);
extern boolean_t smmu_dev_sid_selected(smmu_t *, uint32_t);
extern void smmu_strtab_init(smmu_t *);
extern void smmu_dev_init(smmu_t *);
extern void smmu_dev_ats_off(smmu_t *);
extern smmu_attach_t *smmu_stream_attached(smmu_t *, uint32_t);
extern void smmu_dma_init(void);

extern int smmu_strtab_alloc(smmu_t *);
extern void smmu_strtab_free(smmu_t *);
extern boolean_t smmu_sid_mapped(smmu_t *, uint32_t);

#ifdef __cplusplus
}
#endif

#endif /* _SYS_SMMU_IMPL_H */
