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
 * Emulation of the system registers and instructions that the guest trap
 * configuration (vmm_reset.c) sends to EL2 with EC 0x18: the ID registers,
 * the cache ID registers, ACTLR_EL1, set/way cache maintenance, the debug
 * registers, the physical timer and the SGI registers.  Every other trapped
 * access gets an undefined instruction exception.
 *
 * A vCPU thread can move between CPUs of different types, so the guest sees
 * one set of ID registers, computed at load from every CPU: each field takes
 * the most conservative value over all CPUs, limited to what the vmm saves,
 * restores or traps.  Fields not listed in the tables read as zero.  The
 * cache geometry is synthetic: line sizes are the smallest of all CPUs, and
 * each cache has one set and one way.
 */

#include <sys/types.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/cmn_err.h>
#include <sys/sysmacros.h>
#include <sys/errno.h>
#include <sys/kmem.h>
#include <sys/cpuvar.h>
#include <sys/x_call.h>
#include <sys/controlregs.h>
#include <asm/controlregs.h>

#include "vmm_hyp.h"
#include "vmm_vgic.h"

typedef enum idreg {
	IDR_PFR0,
	IDR_PFR1,
	IDR_DFR0,
	IDR_ISAR0,
	IDR_ISAR1,
	IDR_ISAR2,
	IDR_MMFR0,
	IDR_MMFR1,
	IDR_MMFR2,
	IDR_NREGS
} idreg_t;

typedef struct vmm_cpu_regs {
	uint64_t	vcr_id[IDR_NREGS];
	uint64_t	vcr_ctr;
	uint64_t	vcr_dczid;
	uint64_t	vcr_mpam;
	volatile bool	vcr_valid;
} vmm_cpu_regs_t;

typedef enum idf_rule {
	IDF_LOWER,
	IDF_LOWER_SIGNED,
	IDF_FIXED
} idf_rule_t;

typedef struct idfield {
	uint8_t		idf_shift;
	uint8_t		idf_rule;
	uint8_t		idf_val;	/* the cap, or the fixed value */
} idfield_t;

#define	IDF_U(s, cap)	{ (s), IDF_LOWER, (cap) }
#define	IDF_S(s, cap)	{ (s), IDF_LOWER_SIGNED, (cap) }
#define	IDF_F(s, val)	{ (s), IDF_FIXED, (val) }
#define	IDF_END		{ 0xff, IDF_FIXED, 0 }

static const idfield_t idf_pfr0[] = {
	IDF_F(0, 1),		/* EL0, AArch64 only */
	IDF_F(4, 1),		/* EL1, AArch64 only */
	IDF_U(12, 1),		/* EL3 */
	IDF_S(16, 1),		/* FP */
	IDF_S(20, 1),		/* AdvSIMD */
	IDF_F(24, 1),		/* GIC system registers */
	IDF_U(48, 1),		/* DIT */
	IDF_U(56, 1),		/* CSV2, without SCXTNUM_ELx */
	IDF_U(60, 1),		/* CSV3 */
	IDF_END
};

static const idfield_t idf_pfr1[] = {
	IDF_U(0, 1),		/* BT */
	IDF_U(4, 2),		/* SSBS */
	IDF_U(32, 1),		/* CSV2_frac */
	IDF_END
};

/* Debug architecture v8.0 with two breakpoints and two watchpoints */
static const idfield_t idf_dfr0[] = {
	IDF_F(0, 6),		/* DebugVer */
	IDF_F(12, 1),		/* BRPs */
	IDF_F(20, 1),		/* WRPs */
	IDF_F(36, 0xf),		/* DoubleLock, not implemented */
	IDF_END
};

static const idfield_t idf_isar0[] = {
	IDF_U(4, 2),		/* AES */
	IDF_U(8, 1),		/* SHA1 */
	IDF_U(12, 2),		/* SHA2 */
	IDF_U(16, 1),		/* CRC32 */
	IDF_U(20, 2),		/* Atomic */
	IDF_U(28, 1),		/* RDM */
	IDF_U(32, 1),		/* SHA3 */
	IDF_U(36, 1),		/* SM3 */
	IDF_U(40, 1),		/* SM4 */
	IDF_U(44, 1),		/* DP */
	IDF_U(48, 1),		/* FHM */
	IDF_U(52, 2),		/* TS */
	IDF_U(56, 2),		/* TLB */
	IDF_U(60, 1),		/* RNDR */
	IDF_END
};

static const idfield_t idf_isar1[] = {
	IDF_U(0, 2),		/* DPB */
	IDF_U(12, 1),		/* JSCVT */
	IDF_U(16, 1),		/* FCMA */
	IDF_U(20, 2),		/* LRCPC */
	IDF_U(32, 1),		/* FRINTTS */
	IDF_U(36, 1),		/* SB */
	IDF_U(40, 1),		/* SPECRES */
	IDF_U(44, 2),		/* BF16 */
	IDF_U(48, 1),		/* DGH */
	IDF_U(52, 1),		/* I8MM */
	IDF_END
};

static const idfield_t idf_isar2[] = {
	IDF_U(4, 1),		/* RPRES */
	IDF_U(20, 1),		/* BC */
	IDF_U(28, 1),		/* CLRBHB */
	IDF_U(40, 1),		/* PRFMSLC */
	IDF_U(48, 1),		/* RPRFM */
	IDF_U(52, 1),		/* CSSC */
	IDF_END
};

/* PARange is at most 40 bits, the smallest size covering the 39-bit IPA. */
static const idfield_t idf_mmfr0[] = {
	IDF_U(0, 2),		/* PARange */
	IDF_U(4, 2),		/* ASIDBits */
	IDF_U(20, 1),		/* TGran16 */
	IDF_S(24, 0),		/* TGran64 */
	IDF_S(28, 0),		/* TGran4 */
	IDF_F(32, 1),		/* TGran16_2, no stage 2 */
	IDF_F(36, 1),		/* TGran64_2, no stage 2 */
	IDF_F(40, 1),		/* TGran4_2, no stage 2 */
	IDF_U(44, 1),		/* ExS */
	IDF_END
};

static const idfield_t idf_mmfr1[] = {
	IDF_U(0, 2),		/* HAFDBS */
	IDF_U(12, 2),		/* HPDS */
	IDF_U(20, 3),		/* PAN */
	IDF_U(36, 2),		/* ETS */
	IDF_U(44, 1),		/* AFP */
	IDF_U(48, 1),		/* nTLBPA */
	IDF_U(52, 1),		/* TIDCP1 */
	IDF_U(56, 1),		/* CMOW */
	IDF_U(60, 1),		/* ECBHB */
	IDF_END
};

static const idfield_t idf_mmfr2[] = {
	IDF_U(0, 1),		/* CnP */
	IDF_U(4, 1),		/* UAO */
	IDF_U(12, 1),		/* IESB */
	IDF_U(16, 1),		/* VARange */
	IDF_U(28, 1),		/* ST */
	IDF_U(32, 1),		/* AT */
	IDF_U(48, 1),		/* TTL */
	IDF_U(52, 2),		/* BBM */
	IDF_U(60, 1),		/* E0PD */
	IDF_END
};

typedef struct idreg_def {
	uint8_t		ird_crm;
	uint8_t		ird_op2;
	idreg_t		ird_reg;
	const idfield_t	*ird_fields;
} idreg_def_t;

static const idreg_def_t idreg_defs[] = {
	{ 4, 0, IDR_PFR0, idf_pfr0 },
	{ 4, 1, IDR_PFR1, idf_pfr1 },
	{ 5, 0, IDR_DFR0, idf_dfr0 },
	{ 6, 0, IDR_ISAR0, idf_isar0 },
	{ 6, 1, IDR_ISAR1, idf_isar1 },
	{ 6, 2, IDR_ISAR2, idf_isar2 },
	{ 7, 0, IDR_MMFR0, idf_mmfr0 },
	{ 7, 1, IDR_MMFR1, idf_mmfr1 },
	{ 7, 2, IDR_MMFR2, idf_mmfr2 },
};

#define	ID_FIELD(v, s)		(((v) >> (s)) & 0xf)
#define	PFR0_MPAM(v)		ID_FIELD(v, 40)
#define	PFR1_MPAM_FRAC(v)	ID_FIELD(v, 16)
#define	MPAMIDR_HAS_HCR		(1UL << 17)
#define	MPAMIDR_HAS_TIDR	(1UL << 58)

#define	CTR_RES1		(1UL << 31)
#define	CTR_L1IP_PIPT		3
#define	CTR_L1IP_VIPT		2

/* Index of an ID register in the op0=3, op1=0, CRn=0 space */
#define	ID_INDEX(crm, op2)	(((crm) << 3) | (op2))
#define	ID_NINDEX		64

#define	SYSREG(op0, op1, crn, crm, op2)	\
	(((op0) << 14) | ((op1) << 11) | ((crn) << 7) | ((crm) << 3) | (op2))

#define	SR_ACTLR_EL1		SYSREG(3, 0, 1, 0, 1)
#define	SR_CCSIDR_EL1		SYSREG(3, 1, 0, 0, 0)
#define	SR_CLIDR_EL1		SYSREG(3, 1, 0, 0, 1)
#define	SR_AIDR_EL1		SYSREG(3, 1, 0, 0, 7)
#define	SR_CSSELR_EL1		SYSREG(3, 2, 0, 0, 0)
#define	SR_CTR_EL0		SYSREG(3, 3, 0, 0, 1)
#define	SR_ICC_SGI1R_EL1	SYSREG(3, 0, 12, 11, 5)
#define	SR_ICC_ASGI1R_EL1	SYSREG(3, 0, 12, 11, 6)
#define	SR_ICC_SGI0R_EL1	SYSREG(3, 0, 12, 11, 7)
#define	SR_ICC_SRE_EL1		SYSREG(3, 0, 12, 12, 5)

/* ICC_SRE_EL1: system register interface, IRQ and FIQ bypass disabled */
#define	ICC_SRE_EL1_VAL		0x7
#define	SR_DC_ISW		SYSREG(1, 0, 7, 6, 2)
#define	SR_DC_CSW		SYSREG(1, 0, 7, 10, 2)
#define	SR_DC_CISW		SYSREG(1, 0, 7, 14, 2)

#define	SR_OSDTRRX_EL1		SYSREG(2, 0, 0, 0, 2)
#define	SR_MDCCINT_EL1		SYSREG(2, 0, 0, 2, 0)
#define	SR_MDSCR_EL1		SYSREG(2, 0, 0, 2, 2)
#define	SR_OSDTRTX_EL1		SYSREG(2, 0, 0, 3, 2)
#define	SR_OSECCR_EL1		SYSREG(2, 0, 0, 6, 2)
#define	SR_MDRAR_EL1		SYSREG(2, 0, 1, 0, 0)
#define	SR_OSLAR_EL1		SYSREG(2, 0, 1, 0, 4)
#define	SR_OSLSR_EL1		SYSREG(2, 0, 1, 1, 4)
#define	SR_OSDLR_EL1		SYSREG(2, 0, 1, 3, 4)
#define	SR_DBGPRCR_EL1		SYSREG(2, 0, 1, 4, 4)
#define	SR_DBGCLAIMSET_EL1	SYSREG(2, 0, 7, 8, 6)
#define	SR_DBGCLAIMCLR_EL1	SYSREG(2, 0, 7, 9, 6)
#define	SR_DBGAUTHSTATUS_EL1	SYSREG(2, 0, 7, 14, 6)
#define	SR_MDCCSR_EL0		SYSREG(2, 3, 0, 1, 0)
#define	SR_DBGDTR_EL0		SYSREG(2, 3, 0, 4, 0)
#define	SR_DBGDTRRX_EL0		SYSREG(2, 3, 0, 5, 0)

/* OSLSR_EL1.OSLM = 0b10: the OS lock is implemented. */
#define	OSLSR_OSLM		0x8
#define	OSLSR_OSLK		0x2

/* As advertised in ID_AA64DFR0_EL1 */
#define	GUEST_NBRPS		2
#define	GUEST_NWRPS		2

#define	CSSELR_MASK		0xfUL

static vmm_cpu_regs_t *sysreg_cpus;
static uint64_t sysreg_guest_id[ID_NINDEX];
static uint64_t sysreg_guest_ctr;
static uint64_t sysreg_guest_clidr;

static int
sysreg_read_cpu(xc_arg_t arg1, xc_arg_t arg2 __unused, xc_arg_t arg3 __unused)
{
	vmm_cpu_regs_t *r = &((vmm_cpu_regs_t *)arg1)[CPU->cpu_id];

	r->vcr_id[IDR_PFR0] = read_id_aa64pfr0();
	r->vcr_id[IDR_PFR1] = read_id_aa64pfr1();
	r->vcr_id[IDR_DFR0] = read_id_aa64dfr0();
	r->vcr_id[IDR_ISAR0] = read_id_aa64isar0();
	r->vcr_id[IDR_ISAR1] = read_id_aa64isar1();
	r->vcr_id[IDR_ISAR2] = read_id_aa64isar2();
	r->vcr_id[IDR_MMFR0] = read_id_aa64mmfr0();
	r->vcr_id[IDR_MMFR1] = read_id_aa64mmfr1();
	r->vcr_id[IDR_MMFR2] = read_id_aa64mmfr2();
	r->vcr_ctr = read_ctr_el0();
	r->vcr_dczid = read_dczid_el0();

	r->vcr_mpam = 0;
	if (PFR0_MPAM(r->vcr_id[IDR_PFR0]) != 0 ||
	    PFR1_MPAM_FRAC(r->vcr_id[IDR_PFR1]) != 0) {
		const uint64_t idr = read_mpamidr_el1();

		r->vcr_mpam = HYP_MPAM_PRESENT;
		if ((idr & MPAMIDR_HAS_HCR) != 0)
			r->vcr_mpam |= HYP_MPAM_HCR;
		if ((idr & MPAMIDR_HAS_TIDR) != 0)
			r->vcr_mpam |= HYP_MPAM_TIDR;
	}
	membar_producer();
	r->vcr_valid = true;
	return (0);
}

static uint64_t
sysreg_id_field(idreg_t reg, const idfield_t *f)
{
	int64_t v = INT64_MAX;

	if (f->idf_rule == IDF_FIXED)
		return ((uint64_t)f->idf_val << f->idf_shift);

	for (uint_t c = 0; c < NCPU; c++) {
		const vmm_cpu_regs_t *r = &sysreg_cpus[c];
		int64_t fv;

		if (!r->vcr_valid)
			continue;
		fv = (int64_t)ID_FIELD(r->vcr_id[reg], f->idf_shift);
		if (f->idf_rule == IDF_LOWER_SIGNED && fv >= 8)
			fv -= 16;
		v = MIN(v, fv);
	}
	v = MIN(v, (int64_t)f->idf_val);
	return (((uint64_t)v & 0xf) << f->idf_shift);
}

/*
 * Line sizes and DIC/IDC take the weakest value of any CPU, the granules the
 * largest.  A CWG or ERG of 0 means no information and stays 0.
 */
static uint64_t
sysreg_guest_ctr_value(void)
{
	uint64_t iminline = 0xf, dminline = 0xf, erg = 0, cwg = 0;
	bool pipt = true, dic = true, idc = true, erg_none = false;
	bool cwg_none = false;

	for (uint_t c = 0; c < NCPU; c++) {
		const vmm_cpu_regs_t *r = &sysreg_cpus[c];
		const uint64_t ctr = r->vcr_ctr;

		if (!r->vcr_valid)
			continue;
		iminline = MIN(iminline, CTR_IMINLINE(ctr));
		dminline = MIN(dminline, CTR_DMINLINE(ctr));
		pipt = pipt && CTR_L1IP(ctr) == CTR_L1IP_PIPT;
		dic = dic && CTR_DIC(ctr) != 0;
		idc = idc && CTR_IDC(ctr) != 0;
		if (CTR_ERG(ctr) == 0)
			erg_none = true;
		if (CTR_CWG(ctr) == 0)
			cwg_none = true;
		erg = MAX(erg, CTR_ERG(ctr));
		cwg = MAX(cwg, CTR_CWG(ctr));
	}
	if (erg_none)
		erg = 0;
	if (cwg_none)
		cwg = 0;

	return (CTR_RES1 | (dic ? (1UL << 29) : 0) | (idc ? (1UL << 28) : 0) |
	    (cwg << 24) | (erg << 20) | (dminline << 16) |
	    ((pipt ? CTR_L1IP_PIPT : CTR_L1IP_VIPT) << 14) | iminline);
}

/*
 * Separate L1 instruction and data caches and a unified L2.  With IDC the
 * points of unification are at level 0, as CTR_EL0.IDC requires.
 */
static uint64_t
sysreg_guest_clidr_value(uint64_t ctr)
{
	uint64_t clidr = 0x3 | (0x4 << 3) | (2UL << 24);

	if (CTR_IDC(ctr) == 0)
		clidr |= (1UL << 21) | (1UL << 27);
	return (clidr);
}

int
vmm_sysreg_init(void)
{
	uint64_t dczid = 0;
	bool dczid_seen = false;

	sysreg_cpus = kmem_zalloc(NCPU * sizeof (vmm_cpu_regs_t), KM_SLEEP);

	kpreempt_disable();
	xc_call((xc_arg_t)sysreg_cpus, 0, 0, CPUSET2BV(cpu_ready_set),
	    sysreg_read_cpu);
	kpreempt_enable();

	if (!sysreg_cpus[CPU->cpu_id].vcr_valid) {
		vmm_sysreg_fini();
		return (ENXIO);
	}

	bzero(sysreg_guest_id, sizeof (sysreg_guest_id));
	for (uint_t i = 0; i < ARRAY_SIZE(idreg_defs); i++) {
		const idreg_def_t *d = &idreg_defs[i];
		uint64_t v = 0;

		for (const idfield_t *f = d->ird_fields; f->idf_shift != 0xff;
		    f++)
			v |= sysreg_id_field(d->ird_reg, f);
		sysreg_guest_id[ID_INDEX(d->ird_crm, d->ird_op2)] = v;
	}
	sysreg_guest_ctr = sysreg_guest_ctr_value();
	sysreg_guest_clidr = sysreg_guest_clidr_value(sysreg_guest_ctr);

	/* DCZID_EL0 cannot be trapped without FGT; guests see the real one. */
	for (uint_t c = 0; c < NCPU; c++) {
		if (!sysreg_cpus[c].vcr_valid)
			continue;
		if (dczid_seen && sysreg_cpus[c].vcr_dczid != dczid) {
			cmn_err(CE_WARN, "vmm: DCZID_EL0 differs between CPUs");
			break;
		}
		dczid = sysreg_cpus[c].vcr_dczid;
		dczid_seen = true;
	}
	return (0);
}

void
vmm_sysreg_fini(void)
{
	if (sysreg_cpus != NULL) {
		kmem_free(sysreg_cpus, NCPU * sizeof (vmm_cpu_regs_t));
		sysreg_cpus = NULL;
	}
}

/*
 * The guest's value of the ID register at op0=3, op1=0, CRn=0, CRm=crm,
 * op2=op2.
 */
uint64_t
vmm_sysreg_guest_id(uint_t crm, uint_t op2)
{
	VERIFY3U(crm, <, 8);
	VERIFY3U(op2, <, 8);
	return (sysreg_guest_id[ID_INDEX(crm, op2)]);
}

/*
 * The HYP_MPAM_ flags of a CPU, with HYP_MPAM_SURVEYED clear if the CPU was
 * not online when the vmm loaded.
 */
uint64_t
vmm_sysreg_cpu_mpam(processorid_t cpu)
{
	const vmm_cpu_regs_t *r;

	VERIFY3S(cpu, >=, 0);
	VERIFY3S(cpu, <, NCPU);
	r = &sysreg_cpus[cpu];
	if (!r->vcr_valid)
		return (0);
	return (r->vcr_mpam | HYP_MPAM_SURVEYED);
}

static vmm_sysreg_res_t
sysreg_ro(bool read, uint64_t *valp, uint64_t val)
{
	if (!read)
		return (VSR_UNDEF);
	*valp = val;
	return (VSR_DONE);
}

static vmm_sysreg_res_t
sysreg_raz_wi(bool read, uint64_t *valp)
{
	if (read)
		*valp = 0;
	return (VSR_DONE);
}

static vmm_sysreg_res_t
sysreg_wo(bool read)
{
	return (read ? VSR_UNDEF : VSR_DONE);
}

/*
 * Debug registers read as zero and ignore writes, except the OS lock, which
 * keeps its state.  Breakpoints and watchpoints beyond the advertised count,
 * and the trace registers, are undefined.
 */
static vmm_sysreg_res_t
sysreg_debug(hypctx_t *hc, uint_t key, uint_t op1, uint_t crn, uint_t crm,
    uint_t op2, bool read, uint64_t *valp)
{
	if (op1 == 0 && crn == 0 && op2 >= 4) {
		const uint_t n = (op2 < 6) ? GUEST_NBRPS : GUEST_NWRPS;

		if (crm >= n)
			return (VSR_UNDEF);
		return (sysreg_raz_wi(read, valp));
	}

	switch (key) {
	case SR_OSDTRRX_EL1:
	case SR_MDCCINT_EL1:
	case SR_MDSCR_EL1:
	case SR_OSDTRTX_EL1:
	case SR_OSECCR_EL1:
	case SR_OSDLR_EL1:
	case SR_DBGPRCR_EL1:
	case SR_DBGCLAIMSET_EL1:
	case SR_DBGCLAIMCLR_EL1:
	case SR_DBGDTR_EL0:
	case SR_DBGDTRRX_EL0:
		return (sysreg_raz_wi(read, valp));
	case SR_MDRAR_EL1:
	case SR_DBGAUTHSTATUS_EL1:
	case SR_MDCCSR_EL0:
		return (sysreg_ro(read, valp, 0));
	case SR_OSLAR_EL1:
		if (read)
			return (VSR_UNDEF);
		hc->hc_oslsr_el1 = OSLSR_OSLM |
		    (((*valp & 1) != 0) ? OSLSR_OSLK : 0);
		return (VSR_DONE);
	case SR_OSLSR_EL1:
		return (sysreg_ro(read, valp, hc->hc_oslsr_el1));
	default:
		return (VSR_UNDEF);
	}
}

static vmm_sysreg_res_t
sysreg_emulate(hypctx_t *hc, uint_t op0, uint_t op1, uint_t crn, uint_t crm,
    uint_t op2, bool read, uint64_t *valp)
{
	const uint_t key = SYSREG(op0, op1, crn, crm, op2);

	if (op0 == 3 && op1 == 0 && crn == 0) {
		uint64_t val;

		if (crm == 0 && op2 == 0)
			val = hc->hc_vpidr;
		else if (crm == 0 && op2 == 5)
			val = hc->hc_vmpidr;
		else if (crm == 0)
			val = 0;
		else
			val = sysreg_guest_id[ID_INDEX(crm, op2)];
		return (sysreg_ro(read, valp, val));
	}
	if (op0 == 2)
		return (sysreg_debug(hc, key, op1, crn, crm, op2, read, valp));
	if (op0 == 3 && op1 == 3 && crn == 14)
		return (vmm_vtimer_access(hc, ID_INDEX(crm, op2), read, valp));

	switch (key) {
	case SR_ACTLR_EL1:
		return (sysreg_raz_wi(read, valp));
	case SR_CCSIDR_EL1: {
		const uint64_t line = ((hc->hc_csselr_el1 & 1) != 0) ?
		    CTR_IMINLINE(sysreg_guest_ctr) :
		    CTR_DMINLINE(sysreg_guest_ctr);

		/* LineSize is log2(bytes) - 4; NumSets and Associativity 0 */
		return (sysreg_ro(read, valp, line >= 2 ? line - 2 : 0));
	}
	case SR_CLIDR_EL1:
		return (sysreg_ro(read, valp, sysreg_guest_clidr));
	case SR_AIDR_EL1:
		return (sysreg_ro(read, valp, 0));
	case SR_CSSELR_EL1:
		if (read)
			*valp = hc->hc_csselr_el1;
		else
			hc->hc_csselr_el1 = *valp & CSSELR_MASK;
		return (VSR_DONE);
	case SR_CTR_EL0:
		return (sysreg_ro(read, valp, sysreg_guest_ctr));
	case SR_ICC_SGI1R_EL1:
		if (!read)
			vmm_vgic_sgi(hc->hc_vgic, *valp);
		return (sysreg_wo(read));
	case SR_ICC_ASGI1R_EL1:
	case SR_ICC_SGI0R_EL1:
		/* Every vGIC interrupt is in Group 1. */
		return (sysreg_wo(read));
	case SR_ICC_SRE_EL1:
		/* Only if ICC_SRE_EL2.Enable were clear */
		if (read)
			*valp = ICC_SRE_EL1_VAL;
		return (VSR_DONE);
	case SR_DC_ISW:
	case SR_DC_CSW:
	case SR_DC_CISW:
		/* Stage 2 forces write-back cacheable (FWB); nothing to do. */
		return (sysreg_wo(read));
	default:
		return (VSR_UNDEF);
	}
}

/*
 * Emulate the trapped MSR, MRS or SYS instruction described by the ISS of an
 * EC 0x18 exit.  On VSR_DONE the guest register is updated; the caller steps
 * the PC.
 */
vmm_sysreg_res_t
vmm_sysreg_access(hypctx_t *hc, uint64_t iss)
{
	const uint_t rt = ISS_SYS_RT(iss);
	const bool read = (iss & ISS_SYS_READ) != 0;
	uint64_t val = (read || rt == 31) ? 0 : hc->hc_x[rt];
	vmm_sysreg_res_t res;

	res = sysreg_emulate(hc, ISS_SYS_OP0(iss), ISS_SYS_OP1(iss),
	    ISS_SYS_CRN(iss), ISS_SYS_CRM(iss), ISS_SYS_OP2(iss), read, &val);
	if (res == VSR_DONE && read && rt != 31)
		hc->hc_x[rt] = val;
	return (res);
}
