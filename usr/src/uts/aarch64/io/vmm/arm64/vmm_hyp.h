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
#include <sys/processor.h>
#include <sys/fp.h>
#include <sys/hypregs.h>
#include <asm/controlregs.h>

#ifdef __cplusplus
extern "C" {
#endif

#define	HYP_ICH_APR_MAX		4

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
	uint64_t	hh_pad[15];	/* one cache line multiple */
} hyp_host_t;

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

	kfpu_t		hc_fp;
} hypctx_t;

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
tlbi_vmalls12e1is(void)
{
	__asm__ __volatile__("tlbi vmalls12e1is" ::: "memory");
}

static __inline__ void
tlbi_alle1is(void)
{
	__asm__ __volatile__("tlbi alle1is" ::: "memory");
}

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
extern void vmm_reset_vcpu(hypctx_t *, int, uint64_t);

#ifdef __cplusplus
}
#endif

#endif /* !_ASM */

#endif /* _VMM_HYP_H */
