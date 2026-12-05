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
 * VM exit handling for arm64 guests: MMIO emulation, unimplemented HVC and SMC
 * calls, and VM suspension.
 */

#include <sys/types.h>

#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <machine/vmm.h>
#include <vmmapi.h>

#include "bhyverun.h"
#include "config.h"
#include "debug.h"
#include "mem.h"
#include "vmexit.h"

/* SMCCC_RET_NOT_SUPPORTED */
#define	SMCCC_NOT_SUPPORTED	(-1L)

static struct vm_entry *vmentry;

int
vmentry_init(int ncpus)
{
	vmentry = calloc(ncpus, sizeof (*vmentry));
	return (vmentry == NULL ? -1 : 0);
}

struct vm_entry *
vmentry_vcpu(int vcpuid)
{
	return (&vmentry[vcpuid]);
}

static void
vmentry_mmio_read(struct vcpu *vcpu, uint64_t gpa, uint8_t bytes,
    uint64_t data)
{
	struct vm_entry *entry = &vmentry[vcpu_id(vcpu)];
	struct vm_mmio *mmio = &entry->u.mmio;

	assert(entry->cmd == VEC_DEFAULT);

	entry->cmd = VEC_FULFILL_MMIO;
	mmio->bytes = bytes;
	mmio->read = 1;
	mmio->gpa = gpa;
	mmio->data = data;
}

static void
vmentry_mmio_write(struct vcpu *vcpu, uint64_t gpa, uint8_t bytes)
{
	struct vm_entry *entry = &vmentry[vcpu_id(vcpu)];
	struct vm_mmio *mmio = &entry->u.mmio;

	assert(entry->cmd == VEC_DEFAULT);

	entry->cmd = VEC_FULFILL_MMIO;
	mmio->bytes = bytes;
	mmio->read = 0;
	mmio->gpa = gpa;
	mmio->data = 0;
}

static int
vmexit_mmio(struct vmctx *ctx __unused, struct vcpu *vcpu, struct vm_exit *vme)
{
	struct vm_mmio mmio = vme->u.mmio;
	int err;

	/*
	 * Device handlers assume an access lies within one registered range.
	 * Every range is aligned to at least its size, which is at least 4
	 * bytes, so a naturally aligned access cannot straddle two of them.
	 */
	if ((mmio.bytes != 1 && mmio.bytes != 2 && mmio.bytes != 4 &&
	    mmio.bytes != 8) || (mmio.gpa & (mmio.bytes - 1)) != 0) {
		err = ESRCH;
	} else {
		err = emulate_mem(vcpu, &mmio);
	}

	if (err == ESRCH) {
		mmio.data = ~0UL;
		err = 0;
	}
	if (err != 0) {
		EPRINTLN("Unhandled mmio error to 0x%lx: %d", mmio.gpa, err);
		return (VMEXIT_ABORT);
	}

	if (mmio.read != 0) {
		if (mmio.bytes < 8)
			mmio.data &= (1UL << (mmio.bytes * 8)) - 1;
		vmentry_mmio_read(vcpu, mmio.gpa, mmio.bytes, mmio.data);
	} else {
		vmentry_mmio_write(vcpu, mmio.gpa, mmio.bytes);
	}
	return (VMEXIT_CONTINUE);
}

/*
 * The kernel answers the SMCCC architecture calls and PSCI through HVC #0,
 * which is the conduit the device tree names.  Nothing else is implemented.
 */
static int
vmexit_hvc_smc(struct vmctx *ctx __unused, struct vcpu *vcpu,
    struct vm_exit *vme __unused)
{
	if (vm_set_register(vcpu, VM_REG_GUEST_X0,
	    (uint64_t)SMCCC_NOT_SUPPORTED) != 0) {
		EPRINTLN("vcpu %d: cannot set X0", vcpu_id(vcpu));
		return (VMEXIT_ABORT);
	}
	return (VMEXIT_CONTINUE);
}

static int
vmexit_wfi(struct vmctx *ctx __unused, struct vcpu *vcpu __unused,
    struct vm_exit *vme __unused)
{
	return (VMEXIT_CONTINUE);
}

/*
 * The arm64 kernel cannot reinitialize a VM, so the VM is destroyed whatever
 * the reason; the exit status tells the caller whether to start it again.
 */
static int
vmexit_suspend(struct vmctx *ctx, struct vcpu *vcpu, struct vm_exit *vme)
{
	enum vm_suspend_how how = vme->u.suspended.how;
	int status;

	fbsdrun_deletecpu(vcpu_id(vcpu));

	switch (how) {
	case VM_SUSPEND_RESET:
		status = 0;
		break;
	case VM_SUSPEND_POWEROFF:
		status = 1;
		break;
	case VM_SUSPEND_HALT:
		status = 2;
		break;
	default:
		EPRINTLN("vmexit_suspend: invalid reason %d", how);
		status = 100;
		break;
	}

	vm_destroy(ctx);
	exit(status);
}

static int
vmexit_unhandled(struct vmctx *ctx __unused, struct vcpu *vcpu,
    struct vm_exit *vme)
{
	EPRINTLN("vcpu %d: unhandled exit at pc 0x%lx: esr 0x%lx far 0x%lx "
	    "hpfar 0x%lx", vcpu_id(vcpu), vme->pc, vme->u.hyp.esr,
	    vme->u.hyp.far, vme->u.hyp.hpfar);
	return (VMEXIT_ABORT);
}

static int
vmexit_paging(struct vmctx *ctx __unused, struct vcpu *vcpu,
    struct vm_exit *vme)
{
	EPRINTLN("vcpu %d: unhandled paging exit at pc 0x%lx: gpa 0x%lx "
	    "type %d", vcpu_id(vcpu), vme->pc, vme->u.paging.gpa,
	    vme->u.paging.fault_type);
	return (VMEXIT_ABORT);
}

static int
vmexit_bogus(struct vmctx *ctx __unused, struct vcpu *vcpu __unused,
    struct vm_exit *vme __unused)
{
	return (VMEXIT_CONTINUE);
}

const vmexit_handler_t vmexit_handlers[VM_EXITCODE_MAX] = {
	[VM_EXITCODE_BOGUS] = vmexit_bogus,
	[VM_EXITCODE_MMIO] = vmexit_mmio,
	[VM_EXITCODE_HVC] = vmexit_hvc_smc,
	[VM_EXITCODE_SMC] = vmexit_hvc_smc,
	[VM_EXITCODE_WFI] = vmexit_wfi,
	[VM_EXITCODE_SUSPENDED] = vmexit_suspend,
	[VM_EXITCODE_UNHANDLED] = vmexit_unhandled,
	[VM_EXITCODE_PAGING] = vmexit_paging,
};
