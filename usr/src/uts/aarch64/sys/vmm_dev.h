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

#ifndef _SYS_VMM_DEV_H
#define	_SYS_VMM_DEV_H

/*
 * ioctl interface of /dev/vmm on arm64.  The structures and ioctl numbers are
 * the subset of the x86 interface that arm64 implements, with the same
 * layout and values.
 */

#include <sys/types.h>
#include <sys/time.h>
#include <sys/vmm.h>

#ifdef __cplusplus
extern "C" {
#endif

struct vm_create_req {
	char		name[VM_MAX_NAMELEN];
	uint64_t	flags;
};

struct vm_destroy_req {
	char		name[VM_MAX_NAMELEN];
};

struct vm_memmap {
	uint64_t	gpa;
	int		segid;		/* memory segment */
	int64_t		segoff;		/* offset into memory segment */
	size_t		len;		/* mmap length */
	int		prot;		/* RWX */
	int		flags;
};
#define	VM_MEMMAP_F_WIRED	0x01

struct vm_munmap {
	uint64_t	gpa;
	size_t		len;
};

#define	VM_MEMSEG_NAME(m)	((m)->name[0] != '\0' ? (m)->name : NULL)
struct vm_memseg {
	int		segid;
	size_t		len;
	char		name[VM_MAX_SEG_NAMELEN];
};

struct vm_register {
	int		cpuid;
	int		regnum;		/* enum vm_reg_name */
	uint64_t	regval;
};

struct vm_suspend {
	enum vm_suspend_how how;
	int		source;
};

struct vm_activate_cpu {
	int		vcpuid;
};

struct vm_run_state {
	int		vcpuid;
	uint32_t	state;		/* enum vcpu_run_state */
	uint8_t		_pad[4];
};

/* Only maxcpus has a meaning on arm64; the guest sees one socket. */
struct vm_cpu_topology {
	uint16_t	sockets;
	uint16_t	cores;
	uint16_t	threads;
	uint16_t	maxcpus;
};

#define	MAX_VM_STATS	64

struct vm_stats {
	int		cpuid;				/* in */
	int		index;				/* in */
	int		num_entries;			/* out */
	struct timeval	tv;
	uint64_t	statbuf[MAX_VM_STATS];
};

struct vm_stat_desc {
	int		index;				/* in */
	char		desc[128];			/* out */
};

struct vm_devmem_offset {
	int		segid;
	off_t		offset;
};

#define	VM_VGIC_V3	3

/* Guest physical addresses of the vGIC registers (VM_ATTACH_VGIC) */
struct vm_vgic_descr {
	uint32_t	vgd_version;	/* VM_VGIC_V3 */
	uint32_t	vgd_pad;
	uint64_t	vgd_dist_start;
	uint64_t	vgd_dist_size;
	uint64_t	vgd_redist_start;
	uint64_t	vgd_redist_size;
};

/* An SPI, by INTID (VM_ASSERT_IRQ, VM_DEASSERT_IRQ, VM_PULSE_IRQ) */
struct vm_irq {
	uint32_t	irq;
};

/* A write of msg to the doorbell at addr (VM_RAISE_MSI) */
struct vm_msi {
	uint64_t	msg;
	uint64_t	addr;
};

struct vmm_resv_query {
	size_t	vrq_free_sz;
	size_t	vrq_alloc_sz;
	size_t	vrq_alloc_transient_sz;
	size_t	vrq_limit;
};

struct vmm_resv_target {
	size_t	vrt_target_sz;
	size_t	vrt_chunk_sz;
	size_t	vrt_result_sz;
};

#define	VMM_CURRENT_INTERFACE_VERSION	21

#define	VMMCTL_IOC_BASE		(('V' << 16) | ('M' << 8))
#define	VMM_IOC_BASE		(('v' << 16) | ('m' << 8))
#define	VMM_LOCK_IOC_BASE	(('v' << 16) | ('l' << 8))
#define	VMM_CPU_IOC_BASE	(('v' << 16) | ('p' << 8))

/* Operations performed on the vmmctl device */
#define	VMM_CREATE_VM		(VMMCTL_IOC_BASE | 0x01)
#define	VMM_DESTROY_VM		(VMMCTL_IOC_BASE | 0x02)
#define	VMM_VM_SUPPORTED	(VMMCTL_IOC_BASE | 0x03)
#define	VMM_INTERFACE_VERSION	(VMMCTL_IOC_BASE | 0x04)

#define	VMM_RESV_QUERY		(VMMCTL_IOC_BASE | 0x10)
#define	VMM_RESV_SET_TARGET	(VMMCTL_IOC_BASE | 0x11)

/* Operations performed in the context of a given vCPU */
#define	VM_RUN			(VMM_CPU_IOC_BASE | 0x01)
#define	VM_SET_REGISTER		(VMM_CPU_IOC_BASE | 0x02)
#define	VM_GET_REGISTER		(VMM_CPU_IOC_BASE | 0x03)
#define	VM_ACTIVATE_CPU		(VMM_CPU_IOC_BASE | 0x10)
#define	VM_GET_RUN_STATE	(VMM_CPU_IOC_BASE | 0x17)
#define	VM_SET_RUN_STATE	(VMM_CPU_IOC_BASE | 0x18)

/* Operations requiring write-locking the VM */
#define	VM_ALLOC_MEMSEG		(VMM_LOCK_IOC_BASE | 0x05)
#define	VM_MMAP_MEMSEG		(VMM_LOCK_IOC_BASE | 0x06)
#define	VM_MUNMAP_MEMSEG	(VMM_LOCK_IOC_BASE | 0x08)
#define	VM_ATTACH_VGIC		(VMM_LOCK_IOC_BASE | 0x40)

/* All other ioctls */
#define	VM_GET_MEMSEG		(VMM_IOC_BASE | 0x02)
#define	VM_MMAP_GETNEXT		(VMM_IOC_BASE | 0x03)
#define	VM_SUSPEND		(VMM_IOC_BASE | 0x12)
#define	VM_STATS_IOC		(VMM_IOC_BASE | 0x16)
#define	VM_STAT_DESC		(VMM_IOC_BASE | 0x17)
#define	VM_GET_TOPOLOGY		(VMM_IOC_BASE | 0x1b)
#define	VM_DESTROY_SELF		(VMM_IOC_BASE | 0x25)
#define	VM_DESTROY_PENDING	(VMM_IOC_BASE | 0x26)
#define	VM_ASSERT_IRQ		(VMM_IOC_BASE | 0x40)
#define	VM_DEASSERT_IRQ		(VMM_IOC_BASE | 0x41)
#define	VM_PULSE_IRQ		(VMM_IOC_BASE | 0x42)
#define	VM_RAISE_MSI		(VMM_IOC_BASE | 0x43)
#define	VM_DEVMEM_GETOFFSET	(VMM_IOC_BASE | 0xff)

#define	VMM_CTL_DEV		"/dev/vmmctl"

#ifdef __cplusplus
}
#endif

#endif /* _SYS_VMM_DEV_H */
