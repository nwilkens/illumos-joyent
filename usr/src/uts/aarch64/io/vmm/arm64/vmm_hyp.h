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

#ifndef _VMM_HYP_H
#define	_VMM_HYP_H

/*
 * Per-vCPU guest context and per-CPU host save area for the VHE world switch
 * in vmm_hyp.c and vmm_hyp_exception.S.  The assembly reaches the fields at
 * the offsets below; vmm_hyp.c checks them with CTASSERT.
 */

#define	HC_X0		0x000
#define	HC_PC		0x0f8
#define	HC_PSTATE	0x100
#define	HC_ESR		0x108
#define	HC_FAR		0x110
#define	HC_HPFAR	0x118
#define	HC_HOST		0x120
#define	HC_EXIT		0x128
#define	HC_TPIDR_EL1	0x130

#define	HH_TPIDR_EL1	0x00
#define	HH_VBAR		0x08
#define	HH_HCR		0x10

/* Values of hc_exit: the guest vector slot that ended the run. */
#define	HYP_EXIT_SYNC		0
#define	HYP_EXIT_IRQ		1
#define	HYP_EXIT_FIQ		2
#define	HYP_EXIT_SERROR		3
#define	HYP_EXIT_SYNC32		4

/* Values of vmm_bhb_mode. */
#define	HYP_BHB_NONE		0
#define	HYP_BHB_CLRBHB		1
#define	HYP_BHB_LOOP		2

#if !defined(_ASM)

#include <sys/types.h>
#include <sys/stdbool.h>
#include <sys/time.h>
#include <sys/processor.h>
#include <sys/fp.h>
#include <sys/hypregs.h>
#include <sys/trap.h>
#include <sys/cpuvar.h>
#include <asm/controlregs.h>
#include <asm/hypregs.h>

#ifdef __cplusplus
extern "C" {
#endif

#define	HYP_ICH_APR_MAX		4

/* Timer interrupt lines, as vmm_vtimer_lines() reports them */
#define	VT_LINE_VTIMER		0x1
#define	VT_LINE_PTIMER		0x2

struct vgic_cpu;

typedef struct hyp_host {
	uint64_t	hh_tpidr_el1;
	uint64_t	hh_vbar;
	uint64_t	hh_hcr;
	uint64_t	hh_cptr;
	uint64_t	hh_mdcr;
	uint64_t	hh_cnthctl;
	uint64_t	hh_cntvoff;
	uint64_t	hh_hcrx;
	uint64_t	hh_hfgrtr;
	uint64_t	hh_hfgwtr;
	uint64_t	hh_hfgitr;
	uint64_t	hh_hdfgrtr;
	uint64_t	hh_hdfgwtr;
	uint64_t	hh_sp_el0;
	uint64_t	hh_tpidr_el0;
	uint64_t	hh_tpidrro_el0;
	uint64_t	hh_ich_vmcr;
	uint64_t	hh_mpam;	/* HYP_MPAM_ flags for this CPU */
	uint64_t	hh_mpam2;
	uint64_t	hh_mpamhcr;
	uint64_t	hh_pad[12];	/* one cache line multiple */
} hyp_host_t;

/* Values of hh_mpam */
#define	HYP_MPAM_PRESENT	0x1
#define	HYP_MPAM_HCR		0x2
#define	HYP_MPAM_TIDR		0x4
#define	HYP_MPAM_SURVEYED	0x8	/* the CPU was seen at load */

typedef struct hypctx {
	/* Fixed layout: see the HC_ offsets above. */
	uint64_t	hc_x[31];
	uint64_t	hc_pc;
	uint64_t	hc_pstate;
	uint64_t	hc_esr;
	uint64_t	hc_far;
	uint64_t	hc_hpfar;
	hyp_host_t	*hc_host;
	uint64_t	hc_exit;
	uint64_t	hc_tpidr_el1;

	/* Guest EL1 and EL0 system registers */
	uint64_t	hc_sp_el0;
	uint64_t	hc_sp_el1;
	uint64_t	hc_elr_el1;
	uint64_t	hc_spsr_el1;
	uint64_t	hc_sctlr_el1;
	uint64_t	hc_cpacr_el1;
	uint64_t	hc_ttbr0_el1;
	uint64_t	hc_ttbr1_el1;
	uint64_t	hc_tcr_el1;
	uint64_t	hc_mair_el1;
	uint64_t	hc_amair_el1;
	uint64_t	hc_vbar_el1;
	uint64_t	hc_esr_el1;
	uint64_t	hc_far_el1;
	uint64_t	hc_afsr0_el1;
	uint64_t	hc_afsr1_el1;
	uint64_t	hc_contextidr_el1;
	uint64_t	hc_cntkctl_el1;
	uint64_t	hc_par_el1;
	uint64_t	hc_tpidr_el0;
	uint64_t	hc_tpidrro_el0;
	uint64_t	hc_cntv_ctl_el0;
	uint64_t	hc_cntv_cval_el0;
	uint64_t	hc_ich_vmcr;
	uint64_t	hc_ich_ap0r[HYP_ICH_APR_MAX];
	uint64_t	hc_ich_ap1r[HYP_ICH_APR_MAX];

	/* EL2 controls for this vCPU */
	uint64_t	hc_hcr;
	uint64_t	hc_cptr;
	uint64_t	hc_mdcr;
	uint64_t	hc_cnthctl;
	uint64_t	hc_cntvoff;
	uint64_t	hc_vpidr;
	uint64_t	hc_vmpidr;

	/* Registers the guest reaches only through traps */
	uint64_t	hc_csselr_el1;
	uint64_t	hc_oslsr_el1;
	uint64_t	hc_cntp_ctl_el0;
	uint64_t	hc_cntp_cval_el0;

	/* Local stage-2 TLB invalidation to do before the next entry */
	uint64_t	hc_tlbi_ipa;

	/* The world switch set CNTV_CTL_EL0.IMASK for this entry. */
	bool		hc_cntv_hwmask;

	/*
	 * With a vGIC, the timer lines sampled for this entry (hc_vt_lines)
	 * decide the virtual timer mask, and the EL1 physical timer stands in
	 * for the guest's while it runs (hc_cntp_armed).
	 */
	bool		hc_vt_vgic;
	bool		hc_cntp_armed;
	uint8_t		hc_vt_lines;

	/* List registers: loaded at entry, and their state at exit */
	uint_t		hc_ich_nlr;
	uint64_t	hc_ich_hcr;
	uint64_t	hc_ich_misr;
	uint64_t	hc_ich_lr[ICH_LR_MAX];
	struct vgic_cpu	*hc_vgic;

	kfpu_t		hc_fp;
} hypctx_t;

/* hc_tlbi_ipa holds the page number with this bit set. */
/* CNTHCTL_EL2 (E2H layout) timer controls with FEAT_ECV and FEAT_NV2p1 */
#define	CNTHCTL_E2H_ECV		(1UL << 12)
#define	CNTHCTL_E2H_EL1TVT	(1UL << 13)
#define	CNTHCTL_E2H_EL1TVCT	(1UL << 14)
#define	CNTHCTL_E2H_EL1NVPCT	(1UL << 15)
#define	CNTHCTL_E2H_EL1NVVCT	(1UL << 16)
#define	CNTHCTL_E2H_CNTVMASK	(1UL << 18)
#define	CNTHCTL_E2H_CNTPMASK	(1UL << 19)

#define	HC_TLBI_VALID		(1UL << 63)

/* Data and instruction abort ISS fields */
#define	ISS_DA_ISV		(1UL << 24)
#define	ISS_DA_SAS(iss)		(((iss) >> 22) & 0x3)
#define	ISS_DA_SSE		(1UL << 21)
#define	ISS_DA_SRT(iss)		(((iss) >> 16) & 0x1f)
#define	ISS_DA_SF		(1UL << 15)
#define	ISS_XA_FNV		(1UL << 10)
#define	ISS_XA_EA		(1UL << 9)
#define	ISS_DA_CM		(1UL << 8)
#define	ISS_XA_S1PTW		(1UL << 7)
#define	ISS_DA_WNR		(1UL << 6)
#define	ISS_XA_FSC(iss)		((iss) & 0x3f)
#define	ISS_XA_FSC_TYPE(iss)	((iss) & 0x3c)
#define	FSC_TYPE_TRANS		0x04
#define	FSC_TYPE_ACCESS		0x08
#define	FSC_TYPE_PERM		0x0c

/* WFx ISS */
#define	ISS_WFX_TI(iss)		((iss) & 0x3)
#define	ISS_WFX_TI_WFI		0x0
#define	ISS_WFX_TI_WFE		0x1
#define	ISS_WFX_TI_WFIT		0x2
#define	ISS_WFX_TI_WFET		0x3

/* MSR, MRS and SYS ISS (EC 0x18) */
#define	ISS_SYS_OP0(iss)	(((iss) >> 20) & 0x3)
#define	ISS_SYS_OP2(iss)	(((iss) >> 17) & 0x7)
#define	ISS_SYS_OP1(iss)	(((iss) >> 14) & 0x7)
#define	ISS_SYS_CRN(iss)	(((iss) >> 10) & 0xf)
#define	ISS_SYS_RT(iss)		(((iss) >> 5) & 0x1f)
#define	ISS_SYS_CRM(iss)	(((iss) >> 1) & 0xf)
#define	ISS_SYS_READ		0x1

/* HVC and SMC ISS */
#define	ISS_HVC_IMM(iss)	((iss) & 0xffff)

/* Exception classes the vmm injects */
#define	ESR_EC_UNKNOWN		0x00UL
#define	ESR_EC_IABT_LOW		0x20UL
#define	ESR_EC_IABT_CUR		0x21UL
#define	ESR_EC_DABT_LOW		0x24UL
#define	ESR_EC_DABT_CUR		0x25UL
#define	FSC_SYNC_EXT_ABORT	0x10

/* Generic timer control bits, as in CNTP_CTL_EL0 and CNTV_CTL_EL0 */
#define	CNT_CTL_ENABLE		0x1
#define	CNT_CTL_IMASK		0x2
#define	CNT_CTL_ISTATUS		0x4

/* Registers that <asm/controlregs.h> and <asm/hypregs.h> lack */
static __inline__ uint64_t
read_vbar(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, vbar_el1" : "=r"(reg) :: "memory");
	return (reg);
}

static __inline__ uint64_t
read_sp_el0(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, sp_el0" : "=r"(reg) :: "memory");
	return (reg);
}

static __inline__ void
write_sp_el0(uint64_t reg)
{
	__asm__ __volatile__("msr sp_el0, %0" :: "r"(reg) : "memory");
}

static __inline__ uint64_t
read_sp_el1(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, sp_el1" : "=r"(reg) :: "memory");
	return (reg);
}

static __inline__ void
write_sp_el1(uint64_t reg)
{
	__asm__ __volatile__("msr sp_el1, %0" :: "r"(reg) : "memory");
}

static __inline__ uint64_t
read_tpidrro_el0(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, tpidrro_el0" : "=r"(reg) :: "memory");
	return (reg);
}

static __inline__ void
write_tpidrro_el0(uint64_t reg)
{
	__asm__ __volatile__("msr tpidrro_el0, %0" :: "r"(reg) : "memory");
}

static __inline__ void
write_par_el1(uint64_t reg)
{
	__asm__ __volatile__("msr par_el1, %0" :: "r"(reg) : "memory");
}

static __inline__ void
tlbi_ipas2e1(uint64_t ipa_page)
{
	__asm__ __volatile__("tlbi ipas2e1, %0" :: "r"(ipa_page) : "memory");
}

static __inline__ void
tlbi_vmalle1(void)
{
	__asm__ __volatile__("tlbi vmalle1" ::: "memory");
}

/* MPAM registers, by encoding so older assemblers accept them */
static __inline__ uint64_t
read_mpamidr_el1(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_0_c10_c4_4" : "=r"(reg) :: "memory");
	return (reg);
}

static __inline__ uint64_t
read_mpam2_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_4_c10_c5_0" : "=r"(reg) :: "memory");
	return (reg);
}

static __inline__ void
write_mpam2_el2(uint64_t reg)
{
	__asm__ __volatile__("msr s3_4_c10_c5_0, %0" :: "r"(reg) : "memory");
}

static __inline__ uint64_t
read_mpamhcr_el2(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, s3_4_c10_c4_0" : "=r"(reg) :: "memory");
	return (reg);
}

static __inline__ void
write_mpamhcr_el2(uint64_t reg)
{
	__asm__ __volatile__("msr s3_4_c10_c4_0, %0" :: "r"(reg) : "memory");
}

static __inline__ uint64_t
read_dczid_el0(void)
{
	uint64_t reg;
	__asm__ __volatile__("mrs %0, dczid_el0" : "=r"(reg) :: "memory");
	return (reg);
}

static __inline__ void
tlbi_vmalls12e1is(void)
{
	__asm__ __volatile__("tlbi vmalls12e1is" ::: "memory");
}

static __inline__ void
tlbi_alle1is(void)
{
	__asm__ __volatile__("tlbi alle1is" ::: "memory");
}

/* CPUs ready for cross calls (mp_startup.c) */
extern cpuset_t cpu_ready_set;

/* vmm_hyp_exception.S */
extern char vmm_guest_vectors[];
extern uint64_t vmm_do_call_guest(hypctx_t *);
extern uint64_t vmm_at_s1e1r(uint64_t);
extern uint32_t vmm_bhb_mode;
extern uint32_t vmm_bhb_loop_k;

/* vmm_hyp.c */
extern int vmm_hyp_init(void);
extern void vmm_hyp_fini(void);
extern hyp_host_t *vmm_hyp_host(processorid_t);
extern uint64_t vmm_hyp_run(hypctx_t *, uint64_t, bool);
extern uint64_t vmm_hyp_vtcr(void);

/* vmm_vmid.c */
extern int vmm_vmid_init(void);
extern void vmm_vmid_fini(void);
extern void vmm_vmid_reset(void);
extern int vmm_vmid_activate(volatile uint64_t *, processorid_t, uint64_t *);
extern void vmm_vmid_release(uint64_t);
extern bool vmm_vmid_16bit(void);

/* vmm_reset.c */
#define	VMM_AFF0_CPUS		16

extern void vmm_reset_vcpu(hypctx_t *, int, uint64_t);
extern uint64_t vmm_vcpu_affinity(uint_t);
extern int vmm_affinity_vcpu(uint64_t, uint_t);

/* vmm_sysreg.c */
typedef enum vmm_sysreg_res {
	VSR_DONE,	/* emulated; step past the instruction */
	VSR_UNDEF,	/* inject an undefined instruction exception */
} vmm_sysreg_res_t;

extern int vmm_sysreg_init(void);
extern void vmm_sysreg_fini(void);
extern vmm_sysreg_res_t vmm_sysreg_access(hypctx_t *, uint64_t);
extern uint64_t vmm_sysreg_guest_id(uint_t, uint_t);
extern uint64_t vmm_sysreg_cpu_mpam(processorid_t);

/* vmm_vtimer.c */
extern int vmm_vtimer_init(void);
extern uint64_t vmm_vtimer_count(const hypctx_t *);
extern vmm_sysreg_res_t vmm_vtimer_access(hypctx_t *, uint_t, bool,
    uint64_t *);
extern bool vmm_vtimer_deadline(const hypctx_t *, bool, hrtime_t *);
extern uint_t vmm_vtimer_lines(const hypctx_t *);

/* vmm_smccc.c */
extern int vmm_smccc_init(void);
extern bool vmm_smccc_call(hypctx_t *);

/* vmm_psci.c */
typedef enum vmm_psci_res {
	VPSCI_NONE,	/* not a PSCI call */
	VPSCI_DONE,	/* answered in x0; resume the guest */
	VPSCI_OFF,	/* CPU_OFF: the vCPU stops */
} vmm_psci_res_t;

struct vcpu;
extern vmm_psci_res_t vmm_psci_call(hypctx_t *, struct vcpu *);

#ifdef __cplusplus
}
#endif

#endif /* !_ASM */

#endif /* _VMM_HYP_H */
