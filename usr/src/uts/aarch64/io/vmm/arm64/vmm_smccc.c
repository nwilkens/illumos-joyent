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
 * The Arm Architecture Calls of the SMC Calling Convention (DEN0028), as the
 * guest sees them through HVC #0 or a trapped SMC #0: SMCCC_VERSION,
 * SMCCC_ARCH_FEATURES and the Spectre workarounds.  All other calls, PSCI
 * included, exit to userspace.
 *
 * The answers for the workarounds describe this host:
 *
 *	WORKAROUND_1	1 (not affected) if every CPU has CSV2; else 0 if
 *			firmware implements it on every CPU, and the call is
 *			forwarded; else NOT_SUPPORTED.
 *	WORKAROUND_2	NOT_SUPPORTED.  The guest controls PSTATE.SSBS itself
 *			when the CPUs have SSBS; the host applies no
 *			mitigation of its own.
 *	WORKAROUND_3	1 if every CPU has ECBHB or firmware says no CPU is
 *			affected; else 0 if firmware implements it on every
 *			CPU, and the call is forwarded; else 0 if every exit
 *			executes CLRBHB; else NOT_SUPPORTED.  The loop that
 *			vmm_hyp_exception.S runs without CLRBHB uses a count
 *			not published for these cores, so it is not claimed.
 */

#include <sys/types.h>
#include <sys/systm.h>
#include <sys/kmem.h>
#include <sys/cpuvar.h>
#include <sys/x_call.h>
#include <sys/ddi.h>
#include <sys/sunddi.h>
#include <sys/smccc.h>

#include "vmm_hyp.h"

#define	SMCCC_FAST_CALL		(1U << 31)
#define	SMCCC_OWNER(fid)	(((fid) >> 24) & 0x3f)
#define	SMCCC_OWNER_ARCH	0

/* SMCCC version 1.1: the first with SMCCC_ARCH_FEATURES */
#define	SMCCC_VERSION_1_1	0x10001

#define	SMCCC_WA_UNAFFECTED	1

typedef struct smccc_fw {
	int32_t		sf_wa1;
	int32_t		sf_wa3;
	volatile bool	sf_valid;
} smccc_fw_t;

static int32_t smccc_wa1 = SMCCC_NOT_SUPPORTED;
static int32_t smccc_wa3 = SMCCC_NOT_SUPPORTED;
static bool smccc_fw_wa1;
static bool smccc_fw_wa3;

static int
smccc_query_cpu(xc_arg_t arg1, xc_arg_t arg2 __unused, xc_arg_t arg3 __unused)
{
	smccc_fw_t *f = &((smccc_fw_t *)arg1)[CPU->cpu_id];

	if (smccc_arch_features(SMCCC_ARCH_WORKAROUND_1_FID,
	    &f->sf_wa1) != DDI_SUCCESS)
		f->sf_wa1 = SMCCC_NOT_SUPPORTED;
	if (smccc_arch_features(SMCCC_ARCH_WORKAROUND_3_FID,
	    &f->sf_wa3) != DDI_SUCCESS)
		f->sf_wa3 = SMCCC_NOT_SUPPORTED;
	membar_producer();
	f->sf_valid = true;
	return (0);
}

int
vmm_smccc_init(void)
{
	const uint64_t pfr0 = vmm_sysreg_guest_id(4, 0);
	const uint64_t mmfr1 = vmm_sysreg_guest_id(7, 1);
	bool fw_wa1 = true, fw_wa3 = true, wa3_unaffected = true;
	smccc_fw_t *fw;

	fw = kmem_zalloc(NCPU * sizeof (smccc_fw_t), KM_SLEEP);
	kpreempt_disable();
	xc_call((xc_arg_t)fw, 0, 0, CPUSET2BV(cpu_ready_set),
	    smccc_query_cpu);
	kpreempt_enable();

	for (uint_t c = 0; c < NCPU; c++) {
		if (!fw[c].sf_valid)
			continue;
		fw_wa1 = fw_wa1 && fw[c].sf_wa1 == SMCCC_SUCCESS;
		fw_wa3 = fw_wa3 && fw[c].sf_wa3 == SMCCC_SUCCESS;
		wa3_unaffected = wa3_unaffected &&
		    fw[c].sf_wa3 == SMCCC_WA_UNAFFECTED;
	}
	kmem_free(fw, NCPU * sizeof (smccc_fw_t));

	smccc_fw_wa1 = false;
	if (((pfr0 >> 56) & 0xf) != 0) {
		smccc_wa1 = SMCCC_WA_UNAFFECTED;
	} else if (fw_wa1) {
		smccc_wa1 = SMCCC_SUCCESS;
		smccc_fw_wa1 = true;
	} else {
		smccc_wa1 = SMCCC_NOT_SUPPORTED;
	}

	smccc_fw_wa3 = false;
	if (((mmfr1 >> 60) & 0xf) != 0 || wa3_unaffected) {
		smccc_wa3 = SMCCC_WA_UNAFFECTED;
	} else if (fw_wa3) {
		smccc_wa3 = SMCCC_SUCCESS;
		smccc_fw_wa3 = true;
	} else if (vmm_bhb_mode == HYP_BHB_CLRBHB) {
		smccc_wa3 = SMCCC_SUCCESS;
	} else {
		smccc_wa3 = SMCCC_NOT_SUPPORTED;
	}
	return (0);
}

static int32_t
smccc_features(uint32_t fid)
{
	switch (fid) {
	case SMCCC_VERSION_FID:
	case SMCCC_ARCH_FEATURES_FID:
		return (SMCCC_SUCCESS);
	case SMCCC_ARCH_WORKAROUND_1_FID:
		return (smccc_wa1);
	case SMCCC_ARCH_WORKAROUND_3_FID:
		return (smccc_wa3);
	default:
		return (SMCCC_NOT_SUPPORTED);
	}
}

/*
 * Handle an SMCCC call from the guest.  Returns false if userspace must
 * handle it.  Called with preemption disabled, so a forwarded workaround
 * runs on the CPU the guest resumes on.
 */
bool
vmm_smccc_call(hypctx_t *hc)
{
	const uint32_t fid = (uint32_t)hc->hc_x[0];
	int32_t ret;

	if (ISS_HVC_IMM(ESR_ISS(hc->hc_esr)) != 0)
		return (false);
	if ((fid & SMCCC_FAST_CALL) == 0 ||
	    SMCCC_OWNER(fid) != SMCCC_OWNER_ARCH)
		return (false);

	switch (fid) {
	case SMCCC_VERSION_FID:
		ret = SMCCC_VERSION_1_1;
		break;
	case SMCCC_ARCH_FEATURES_FID:
		ret = smccc_features((uint32_t)hc->hc_x[1]);
		break;
	case SMCCC_ARCH_WORKAROUND_1_FID:
		if (smccc_fw_wa1)
			(void) smccc_arch_workaround_1();
		ret = (smccc_wa1 < 0) ? SMCCC_NOT_SUPPORTED : SMCCC_SUCCESS;
		break;
	case SMCCC_ARCH_WORKAROUND_3_FID:
		if (smccc_fw_wa3)
			(void) smccc_arch_workaround_3();
		ret = (smccc_wa3 < 0) ? SMCCC_NOT_SUPPORTED : SMCCC_SUCCESS;
		break;
	default:
		ret = SMCCC_NOT_SUPPORTED;
		break;
	}

	hc->hc_x[0] = (uint64_t)(int64_t)ret;
	hc->hc_x[1] = 0;
	hc->hc_x[2] = 0;
	hc->hc_x[3] = 0;
	return (true);
}
