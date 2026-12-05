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

#ifndef _SYS_VMM_H
#define	_SYS_VMM_H

/*
 * bhyve interface for arm64 guests: register names, VM exits and VM entries.
 */

#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

enum vm_suspend_how {
	VM_SUSPEND_NONE,
	VM_SUSPEND_RESET,
	VM_SUSPEND_POWEROFF,
	VM_SUSPEND_HALT,
	VM_SUSPEND_ERROR,
	VM_SUSPEND_LAST
};

enum vm_reg_name {
	VM_REG_GUEST_X0 = 0,
	VM_REG_GUEST_X1,
	VM_REG_GUEST_X2,
	VM_REG_GUEST_X3,
	VM_REG_GUEST_X4,
	VM_REG_GUEST_X5,
	VM_REG_GUEST_X6,
	VM_REG_GUEST_X7,
	VM_REG_GUEST_X8,
	VM_REG_GUEST_X9,
	VM_REG_GUEST_X10,
	VM_REG_GUEST_X11,
	VM_REG_GUEST_X12,
	VM_REG_GUEST_X13,
	VM_REG_GUEST_X14,
	VM_REG_GUEST_X15,
	VM_REG_GUEST_X16,
	VM_REG_GUEST_X17,
	VM_REG_GUEST_X18,
	VM_REG_GUEST_X19,
	VM_REG_GUEST_X20,
	VM_REG_GUEST_X21,
	VM_REG_GUEST_X22,
	VM_REG_GUEST_X23,
	VM_REG_GUEST_X24,
	VM_REG_GUEST_X25,
	VM_REG_GUEST_X26,
	VM_REG_GUEST_X27,
	VM_REG_GUEST_X28,
	VM_REG_GUEST_X29,
	VM_REG_GUEST_X30,
	VM_REG_GUEST_SP_EL0,
	VM_REG_GUEST_SP_EL1,
	VM_REG_GUEST_PC,
	VM_REG_GUEST_PSTATE,
	VM_REG_GUEST_ELR_EL1,
	VM_REG_GUEST_SPSR_EL1,
	VM_REG_GUEST_SCTLR_EL1,
	VM_REG_GUEST_TTBR0_EL1,
	VM_REG_GUEST_TTBR1_EL1,
	VM_REG_GUEST_TCR_EL1,
	VM_REG_GUEST_MAIR_EL1,
	VM_REG_GUEST_AMAIR_EL1,
	VM_REG_GUEST_VBAR_EL1,
	VM_REG_GUEST_ESR_EL1,
	VM_REG_GUEST_FAR_EL1,
	VM_REG_GUEST_AFSR0_EL1,
	VM_REG_GUEST_AFSR1_EL1,
	VM_REG_GUEST_CONTEXTIDR_EL1,
	VM_REG_GUEST_CPACR_EL1,
	VM_REG_GUEST_CNTKCTL_EL1,
	VM_REG_GUEST_PAR_EL1,
	VM_REG_GUEST_TPIDR_EL0,
	VM_REG_GUEST_TPIDRRO_EL0,
	VM_REG_GUEST_TPIDR_EL1,
	VM_REG_GUEST_CSSELR_EL1,
	VM_REG_GUEST_MPIDR_EL1,
	VM_REG_LAST
};

#define	VM_REG_GUEST_LR		VM_REG_GUEST_X30

#define	VM_MAX_NAMELEN		128
#define	VM_MAX_SEG_NAMELEN	128

/*
 * vCPU n has MPIDR_EL1 affinity Aff1 = n / 16, Aff0 = n % 16, so that every
 * vCPU can be named in the target list of an SGI with RS = 0.
 */
#define	VM_MAXCPU		254

/*
 * Power state of a vCPU.  vCPU 0 starts in VRS_RUN and the others in
 * VRS_HALT; a PSCI CPU_ON from the guest moves a halted vCPU to VRS_PEND_ON
 * until its thread resets it and starts it.
 */
enum vcpu_run_state {
	VRS_HALT	= 0,
	VRS_RUN		= (1 << 1),
	VRS_PEND_ON	= (1 << 14),
};

enum vm_exitcode {
	VM_EXITCODE_BOGUS = 0,
	VM_EXITCODE_MMIO,
	VM_EXITCODE_HVC,
	VM_EXITCODE_SMC,
	VM_EXITCODE_WFI,
	VM_EXITCODE_SUSPENDED,
	VM_EXITCODE_UNHANDLED,
	VM_EXITCODE_PAGING,
	VM_EXITCODE_MAX
};

struct vm_mmio {
	uint8_t		bytes;		/* 1/2/4/8 bytes */
	uint8_t		read;		/* read: 1, write: 0 */
	uint16_t	_pad[3];
	uint64_t	gpa;
	uint64_t	data;
};

/*
 * For HVC, SMC and WFI exits, pc is the address of the trapping instruction
 * and inst_length is 4.  Other exits leave inst_length at 0.
 */
struct vm_exit {
	enum vm_exitcode	exitcode;
	int			inst_length;
	uint64_t		pc;
	union {
		struct vm_mmio	mmio;
		struct {
			uint64_t	esr;
			uint64_t	far;
			uint64_t	hpfar;
		} hyp;
		struct {
			uint64_t	gpa;
			int		fault_type;
		} paging;
		struct {
			enum vm_suspend_how how;
			int		source;
			uint64_t	when;
		} suspended;
	} u;
};

enum vm_entry_cmds {
	VEC_DEFAULT = 0,
	VEC_DISCARD_INSTR,	/* discard pending MMIO emulation */
	VEC_FULFILL_MMIO,	/* entry includes result for MMIO emulation */

	/* Exit to userspace once the vCPU is in a consistent state */
	VEC_FLAG_EXIT_CONSISTENT	= 1 << 31,
};

struct vm_entry {
	int		cpuid;
	uint_t		cmd;		/* see: vm_entry_cmds */
	void		*exit_data;
	union {
		struct vm_mmio	mmio;
	} u;
};

enum vm_create_flags {
	VCF_RESERVOIR_MEM = (1 << 0),
	VCF_TRACK_DIRTY = (1 << 1),
};

#ifdef __cplusplus
}
#endif

#endif /* _SYS_VMM_H */
