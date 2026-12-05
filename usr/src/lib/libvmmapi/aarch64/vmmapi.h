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

#ifndef _VMMAPI_H_
#define	_VMMAPI_H_

/*
 * The arm64 subset of libvmmapi.  Names and calling conventions follow the
 * x86 library where the operation exists on both.
 */

#include <sys/types.h>
#include <sys/time.h>
#include <sys/vmm.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

struct vcpu;
struct vmctx;

enum vm_mmap_style {
	VM_MMAP_NONE,		/* no mapping */
	VM_MMAP_ALL,		/* fully and statically mapped */
	VM_MMAP_SPARSE,		/* mappings created on-demand */
};

/* Flags for vm_set_memflags() */
#define	VM_MEM_F_INCORE	0x01	/* include guest memory in core file */
#define	VM_MEM_F_WIRED	0x02	/* guest memory is wired */

/* Guest RAM starts here; there is no RAM below it. */
#define	VM_HIGHMEM_BASE	0x100000000ULL

int	vm_create(const char *name, uint64_t flags);
struct vmctx *vm_open(const char *name);
void	vm_close(struct vmctx *ctx);
void	vm_destroy(struct vmctx *ctx);
const char *vm_get_name(struct vmctx *ctx);
int	vm_get_device_fd(struct vmctx *ctx);

struct vcpu *vm_vcpu_open(struct vmctx *ctx, int vcpuid);
void	vm_vcpu_close(struct vcpu *vcpu);
int	vcpu_id(struct vcpu *vcpu);
struct vmctx *vcpu_ctx(struct vcpu *vcpu);

int	vm_alloc_memseg(struct vmctx *ctx, int segid, size_t len,
    const char *name);
int	vm_get_memseg(struct vmctx *ctx, int segid, size_t *lenp, char *name,
    size_t namesiz);
int	vm_mmap_memseg(struct vmctx *ctx, uint64_t gpa, int segid, off_t off,
    size_t len, int prot);
int	vm_munmap_memseg(struct vmctx *ctx, uint64_t gpa, size_t len);
int	vm_get_devmem_offset(struct vmctx *ctx, int segid, off_t *mapoff);

int	vm_parse_memsize(const char *optarg, size_t *memsize);
void	vm_set_memflags(struct vmctx *ctx, int flags);
int	vm_get_memflags(struct vmctx *ctx);

/*
 * Guest RAM: one system memory segment of len bytes at VM_HIGHMEM_BASE, also
 * mapped into this process so vm_map_gpa() can reach it.
 */
int	vm_setup_memory(struct vmctx *ctx, size_t len, enum vm_mmap_style vms);
void	*vm_map_gpa(struct vmctx *ctx, uint64_t gpa, size_t len);
uint32_t vm_get_lowmem_limit(struct vmctx *ctx);
size_t	vm_get_lowmem_size(struct vmctx *ctx);
uint64_t vm_get_highmem_base(struct vmctx *ctx);
size_t	vm_get_highmem_size(struct vmctx *ctx);

int	vm_set_register(struct vcpu *vcpu, int reg, uint64_t val);
int	vm_get_register(struct vcpu *vcpu, int reg, uint64_t *retval);
int	vm_activate_cpu(struct vcpu *vcpu);
int	vm_get_run_state(struct vcpu *vcpu, enum vcpu_run_state *state);
int	vm_set_run_state(struct vcpu *vcpu, enum vcpu_run_state state);
int	vm_get_topology(struct vmctx *ctx, uint16_t *sockets, uint16_t *cores,
    uint16_t *threads, uint16_t *maxcpus);
uint64_t *vm_get_stats(struct vcpu *vcpu, struct timeval *ret_tv,
	    int *ret_entries);
const char *vm_get_stat_desc(struct vmctx *ctx, int index);
int	vm_run(struct vcpu *vcpu, const struct vm_entry *entry,
    struct vm_exit *exit);
int	vm_suspend(struct vmctx *ctx, enum vm_suspend_how how);

int	vm_attach_vgic(struct vmctx *ctx, uint64_t dist_start, size_t dist_size,
    uint64_t redist_start, size_t redist_size);
int	vm_assert_irq(struct vmctx *ctx, uint32_t irq);
int	vm_deassert_irq(struct vmctx *ctx, uint32_t irq);
int	vm_pulse_irq(struct vmctx *ctx, uint32_t irq);
int	vm_raise_msi(struct vmctx *ctx, uint64_t addr, uint64_t msg);

#ifdef __cplusplus
}
#endif

#endif /* _VMMAPI_H_ */
