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
 * PSCI 1.0 (Arm DEN0022) for the guest, through HVC #0, the conduit the
 * device tree names.  A vCPU is named by the affinity fields of its MPIDR_EL1
 * (vmm_vcpu_affinity()); any other bit set in a target makes the call fail
 * with INVALID_PARAMETERS.  The SMC32 forms take their arguments from the low
 * 32 bits of the registers.
 *
 * CPU_ON, CPU_OFF and AFFINITY_INFO act on the run state that vmm.c keeps for
 * each vCPU: CPU_ON queues the start of a halted vCPU, which its own thread
 * carries out with a reset to the architectural entry state.  CPU_SUSPEND
 * returns at once, as a standby that ended early.  SYSTEM_OFF and
 * SYSTEM_RESET suspend the VM.
 */

#include <sys/types.h>
#include <sys/errno.h>
#include <sys/systm.h>
#include <sys/cpuvar.h>
#include <sys/psci.h>

#include <sys/vmm.h>
#include <sys/vmm_kernel.h>

#include "vmm_hyp.h"

#define	PSCI_FN_64			0x40000000U
#define	PSCI_FN_VERSION			0x84000000U
#define	PSCI_FN_CPU_SUSPEND		0x84000001U
#define	PSCI_FN_CPU_OFF			0x84000002U
#define	PSCI_FN_CPU_ON			0x84000003U
#define	PSCI_FN_AFFINITY_INFO		0x84000004U
#define	PSCI_FN_MIGRATE_INFO_TYPE	0x84000006U
#define	PSCI_FN_SYSTEM_OFF		0x84000008U
#define	PSCI_FN_SYSTEM_RESET		0x84000009U
#define	PSCI_FN_FEATURES		0x8400000AU
#define	PSCI_FN_FIRST			0x84000000U
#define	PSCI_FN_LAST			0x8400001FU
#define	SMCCC_FN_VERSION		0x80000000U

#define	PSCI_VERSION_1_0		0x00010000
#define	PSCI_AFFINITY_ON		0
#define	PSCI_AFFINITY_OFF		1
#define	PSCI_AFFINITY_ON_PENDING	2
#define	PSCI_TOS_NOT_PRESENT		2

/* For CPU_SUSPEND, 0 also says: original StateID format, no OS-initiated. */
static int32_t
vpsci_features(uint32_t fn)
{
	switch (fn) {
	case PSCI_FN_VERSION:
	case PSCI_FN_CPU_SUSPEND:
	case PSCI_FN_CPU_SUSPEND | PSCI_FN_64:
	case PSCI_FN_CPU_OFF:
	case PSCI_FN_CPU_ON:
	case PSCI_FN_CPU_ON | PSCI_FN_64:
	case PSCI_FN_AFFINITY_INFO:
	case PSCI_FN_AFFINITY_INFO | PSCI_FN_64:
	case PSCI_FN_MIGRATE_INFO_TYPE:
	case PSCI_FN_SYSTEM_OFF:
	case PSCI_FN_SYSTEM_RESET:
	case PSCI_FN_FEATURES:
	case SMCCC_FN_VERSION:
		return (PSCI_SUCCESS);
	default:
		return (PSCI_NOT_SUPPORTED);
	}
}

static int32_t
vpsci_cpu_on(struct vcpu *vcpu, uint64_t target, uint64_t pc,
    uint64_t ctxid)
{
	struct vm *vm = vcpu_vm(vcpu);
	const int id = vmm_affinity_vcpu(target, vm_get_maxcpus(vm));

	if (id < 0)
		return (PSCI_INVALID_PARAMETERS);
	if ((pc & 3) != 0 || pc >= VMM_IPA_SIZE)
		return (PSCI_INVALID_ADDRESS);

	switch (vm_vcpu_power_on(vm, id, pc, ctxid)) {
	case 0:
		return (PSCI_SUCCESS);
	case EALREADY:
		return (PSCI_ALREADY_ON);
	case EINPROGRESS:
		return (PSCI_ON_PENDING);
	default:
		return (PSCI_INVALID_PARAMETERS);
	}
}

static int32_t
vpsci_affinity_info(struct vcpu *vcpu, uint64_t target,
    uint64_t level)
{
	struct vm *vm = vcpu_vm(vcpu);
	const int id = vmm_affinity_vcpu(target, vm_get_maxcpus(vm));
	uint32_t state;

	/* Levels above 0 are optional from PSCI 1.0. */
	if (id < 0 || level != 0 || vm_vcpu_power_state(vm, id, &state) != 0)
		return (PSCI_INVALID_PARAMETERS);

	switch (state) {
	case VRS_RUN:
		return (PSCI_AFFINITY_ON);
	case VRS_PEND_ON:
		return (PSCI_AFFINITY_ON_PENDING);
	default:
		return (PSCI_AFFINITY_OFF);
	}
}

/*
 * Handle a guest HVC that may be a PSCI call.  Called from the vCPU's thread
 * with its state in hc.
 */
vmm_psci_res_t
vmm_psci_call(hypctx_t *hc, struct vcpu *vcpu)
{
	const uint32_t fn = (uint32_t)hc->hc_x[0];
	const uint32_t base = fn & ~PSCI_FN_64;
	const uint64_t esr = hc->hc_esr;
	uint64_t a1 = hc->hc_x[1], a2 = hc->hc_x[2], a3 = hc->hc_x[3];
	int32_t ret;

	if (ESR_EC(esr) != T_HVC || ISS_HVC_IMM(ESR_ISS(esr)) != 0)
		return (VPSCI_NONE);
	if (base < PSCI_FN_FIRST || base > PSCI_FN_LAST)
		return (VPSCI_NONE);
	if ((fn & PSCI_FN_64) == 0) {
		a1 &= UINT32_MAX;
		a2 &= UINT32_MAX;
		a3 &= UINT32_MAX;
	}

	switch (fn) {
	case PSCI_FN_VERSION:
		ret = PSCI_VERSION_1_0;
		break;
	case PSCI_FN_CPU_SUSPEND:
	case PSCI_FN_CPU_SUSPEND | PSCI_FN_64:
		ret = PSCI_SUCCESS;
		break;
	case PSCI_FN_CPU_OFF:
		vm_vcpu_power_off(vcpu);
		return (VPSCI_OFF);
	case PSCI_FN_CPU_ON:
	case PSCI_FN_CPU_ON | PSCI_FN_64:
		ret = vpsci_cpu_on(vcpu, a1, a2, a3);
		break;
	case PSCI_FN_AFFINITY_INFO:
	case PSCI_FN_AFFINITY_INFO | PSCI_FN_64:
		ret = vpsci_affinity_info(vcpu, a1, a2);
		break;
	case PSCI_FN_MIGRATE_INFO_TYPE:
		ret = PSCI_TOS_NOT_PRESENT;
		break;
	case PSCI_FN_SYSTEM_OFF:
	case PSCI_FN_SYSTEM_RESET:
		/* The next entry's bailout check reports the suspension. */
		(void) vm_suspend(vcpu_vm(vcpu), fn == PSCI_FN_SYSTEM_OFF ?
		    VM_SUSPEND_POWEROFF : VM_SUSPEND_RESET, vcpu_vcpuid(vcpu));
		return (VPSCI_DONE);
	case PSCI_FN_FEATURES:
		ret = vpsci_features((uint32_t)a1);
		break;
	default:
		ret = PSCI_NOT_SUPPORTED;
		break;
	}

	hc->hc_x[0] = (uint64_t)(int64_t)ret;
	return (VPSCI_DONE);
}
