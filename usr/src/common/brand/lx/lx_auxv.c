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
 * Copyright 2016 Joyent, Inc.
 * Copyright 2023 MNX Cloud, Inc.
 * Copyright 2026 Edgecast Cloud LLC.
 */

#include <sys/auxv.h>
#include <sys/lx_brand.h>

/*
 * Linux does not make the distinction between 'int' and 'long' when it comes
 * to the format of the aux vector.  In order to properly clear the struct
 * padding present in the native auxv_t in 64-bit, we employ the Linux format.
 */
struct lx_auxv {
	long la_type;
	long la_val;
};

#if defined(__aarch64__)
typedef struct lx_hwcap_map {
	uint8_t		lhm_from;	/* 0: AT_SUN_HWCAP, 1: AT_SUN_HWCAP2 */
	uint8_t		lhm_to;		/* 0: AT_HWCAP, 1: AT_HWCAP2 */
	uint_t		lhm_av;		/* AV_AARCH64_* or AV_AARCH64_2_* */
	ulong_t		lhm_lx;		/* Linux HWCAP_* or HWCAP2_* */
} lx_hwcap_map_t;

/*
 * Linux arm64 capability bits, from arch/arm64/include/uapi/asm/hwcap.h, for
 * the features the native kernel reports.  SVE, SME and the matrix
 * extensions are left out until the lx signal frame carries their state.
 * BTI and MTE are left out because lx does not enforce PROT_BTI and refuses
 * PROT_MTE.  HWCAP_CPUID is never set: it would require emulating EL0 reads
 * of the ID registers.
 */
static const lx_hwcap_map_t lx_hwcap_map[] = {
	{ 0, 0, AV_AARCH64_FP,		1UL << 0 },	/* FP */
	{ 0, 0, AV_AARCH64_ADVSIMD,	1UL << 1 },	/* ASIMD */
	{ 0, 0, AV_AARCH64_AES,		1UL << 3 },	/* AES */
	{ 0, 0, AV_AARCH64_PMULL,	1UL << 4 },	/* PMULL */
	{ 0, 0, AV_AARCH64_SHA1,	1UL << 5 },	/* SHA1 */
	{ 0, 0, AV_AARCH64_SHA256,	1UL << 6 },	/* SHA2 */
	{ 0, 0, AV_AARCH64_CRC32,	1UL << 7 },	/* CRC32 */
	{ 0, 0, AV_AARCH64_LSE,		1UL << 8 },	/* ATOMICS */
	{ 0, 0, AV_AARCH64_FP16,	3UL << 9 },	/* FPHP, ASIMDHP */
	{ 0, 0, AV_AARCH64_RDM,		1UL << 12 },	/* ASIMDRDM */
	{ 0, 0, AV_AARCH64_JSCVT,	1UL << 13 },	/* JSCVT */
	{ 0, 0, AV_AARCH64_FCMA,	1UL << 14 },	/* FCMA */
	{ 0, 0, AV_AARCH64_LRCPC,	1UL << 15 },	/* LRCPC */
	{ 0, 0, AV_AARCH64_DCPOP,	1UL << 16 },	/* DCPOP */
	{ 0, 0, AV_AARCH64_SHA3,	1UL << 17 },	/* SHA3 */
	{ 0, 0, AV_AARCH64_SM3,		1UL << 18 },	/* SM3 */
	{ 0, 0, AV_AARCH64_SM4,		1UL << 19 },	/* SM4 */
	{ 0, 0, AV_AARCH64_DOTPROD,	1UL << 20 },	/* ASIMDDP */
	{ 0, 0, AV_AARCH64_SHA512,	1UL << 21 },	/* SHA512 */
	{ 0, 0, AV_AARCH64_FHM,		1UL << 23 },	/* ASIMDFHM */
	{ 0, 0, AV_AARCH64_DIT,		1UL << 24 },	/* DIT */
	{ 1, 0, AV_AARCH64_2_LSE2,	1UL << 25 },	/* USCAT */
	{ 1, 0, AV_AARCH64_2_ILRCPC,	1UL << 26 },	/* ILRCPC */
	{ 1, 0, AV_AARCH64_2_FLAGM,	1UL << 27 },	/* FLAGM */
	{ 0, 0, AV_AARCH64_SSBS,	1UL << 28 },	/* SSBS */
	{ 0, 0, AV_AARCH64_SB,		1UL << 29 },	/* SB */
	{ 0, 0, AV_AARCH64_PACA,	1UL << 30 },	/* PACA */
	{ 0, 0, AV_AARCH64_PACG,	1UL << 31 },	/* PACG */
	{ 0, 1, AV_AARCH64_DCPODP,	1UL << 0 },	/* DCPODP */
	{ 1, 1, AV_AARCH64_2_FLAGM2,	1UL << 7 },	/* FLAGM2 */
	{ 1, 1, AV_AARCH64_2_FRINTTS,	1UL << 8 },	/* FRINT */
	{ 0, 1, AV_AARCH64_I8MM,	1UL << 13 },	/* I8MM */
	{ 0, 1, AV_AARCH64_BF16,	1UL << 14 },	/* BF16 */
	{ 0, 1, AV_AARCH64_DGH,		1UL << 15 },	/* DGH */
	{ 1, 1, AV_AARCH64_2_RNG,	1UL << 16 },	/* RNG */
	{ 1, 1, AV_AARCH64_2_ECV,	1UL << 19 },	/* ECV */
	{ 1, 1, AV_AARCH64_2_AFP,	1UL << 20 },	/* AFP */
	{ 1, 1, AV_AARCH64_2_RPRES,	1UL << 21 },	/* RPRES */
	{ 1, 1, AV_AARCH64_2_WFXT,	1UL << 31 },	/* WFXT */
	{ 1, 1, AV_AARCH64_2_EBF16,	1UL << 32 },	/* EBF16 */
	{ 1, 1, AV_AARCH64_2_MOPS,	1UL << 43 },	/* MOPS */
	{ 1, 1, AV_AARCH64_2_HBC,	1UL << 44 },	/* HBC */
};

/*
 * Build Linux AT_HWCAP (to == 0) or AT_HWCAP2 (to == 1) from the two native
 * capability words.
 */
static long
lx_hwcap_stol(const uint_t av[2], uint_t to)
{
	ulong_t lx = 0;
	size_t i;

	for (i = 0; i < sizeof (lx_hwcap_map) / sizeof (lx_hwcap_map[0]);
	    i++) {
		const lx_hwcap_map_t *m = &lx_hwcap_map[i];

		if (m->lhm_to == to && (av[m->lhm_from] & m->lhm_av) != 0)
			lx |= m->lhm_lx;
	}

	return ((long)lx);
}

/*
 * Each Linux word draws on both native words, but an auxv entry carries only
 * one.  The native values are the same for every process, so take the other
 * word from the kernel or from getisax(3C).
 */
static void
lx_hwcap_native(uint_t av[2])
{
#if defined(_KERNEL)
	av[0] = auxv_hwcap;
	av[1] = auxv_hwcap_2;
#else
	av[0] = av[1] = 0;
	(void) getisax(av, 2);
#endif
}
#endif /* __aarch64__ */

int
lx_auxv_stol(const auxv_t *ap, auxv_t *oap, const lx_elf_data_t *edp)
{
	struct lx_auxv *loap = (struct lx_auxv *)oap;

	switch (ap->a_type) {
	case AT_BASE:
		loap->la_val = edp->ed_base;
		break;
	case AT_ENTRY:
		loap->la_val = edp->ed_entry;
		break;
	case AT_PHDR:
		loap->la_val = edp->ed_phdr;
		break;
	case AT_PHENT:
		loap->la_val = edp->ed_phent;
		break;
	case AT_PHNUM:
		loap->la_val = edp->ed_phnum;
		break;
	case AT_SUN_BRAND_LX_SYSINFO_EHDR:
		loap->la_type = AT_SYSINFO_EHDR;
		loap->la_val = ap->a_un.a_val;
		return (0);
	case AT_SUN_BRAND_LX_CLKTCK:
		loap->la_type = AT_CLKTCK;
		loap->la_val = ap->a_un.a_val;
		return (0);
#if defined(__aarch64__)
	case AT_SUN_HWCAP:
	case AT_SUN_HWCAP2: {
		uint_t av[2];

		lx_hwcap_native(av);
		if (ap->a_type == AT_SUN_HWCAP) {
			av[0] = (uint_t)ap->a_un.a_val;
			loap->la_type = AT_LX_HWCAP;
			loap->la_val = lx_hwcap_stol(av, 0);
		} else {
			av[1] = (uint_t)ap->a_un.a_val;
			loap->la_type = AT_LX_HWCAP2;
			loap->la_val = lx_hwcap_stol(av, 1);
		}
		return (0);
	}
#endif
	case AT_SUN_AUXFLAGS:
		loap->la_type = AT_SECURE;
		if ((ap->a_un.a_val & AF_SUN_SETUGID) != 0) {
			loap->la_val = 1;
		} else {
			loap->la_val = 0;
		}
		return (0);
	case AT_SUN_GID:
		loap->la_type = AT_LX_EGID;
		loap->la_val = ap->a_un.a_val;
		return (0);
	case AT_SUN_RGID:
		loap->la_type = AT_LX_GID;
		loap->la_val = ap->a_un.a_val;
		return (0);
	case AT_SUN_UID:
		loap->la_type = AT_LX_EUID;
		loap->la_val = ap->a_un.a_val;
		return (0);
	case AT_SUN_RUID:
		loap->la_type = AT_LX_UID;
		loap->la_val = ap->a_un.a_val;
		return (0);
	case AT_EXECFD:
	case AT_PAGESZ:
	case AT_FLAGS:
	case AT_RANDOM:
	case AT_SYSINFO:
	case AT_NULL:
		/* No translate needed */
		loap->la_val = ap->a_un.a_val;
		break;
	default:
		/* All other unrecognized entries are ignored */
		return (1);
	}
	loap->la_type = ap->a_type;
	return (0);
}
