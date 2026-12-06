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

#ifndef _SYS_VMM_KERNEL_H
#define	_SYS_VMM_KERNEL_H

/*
 * Kernel-private interface of the arm64 vmm: the VM and vCPU core in vmm.c
 * and the arm64 backend in arm64/.
 */

#include <sys/types.h>
#include <sys/stdbool.h>
#include <sys/kstat.h>
#include <sys/vmm.h>
#include <sys/vmm_vm.h>
#include <sys/vmm_vcpuset.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Memory attributes of vm_object mappings, as vmm_vm.c names them. */
#define	MTRR_TYPE_UC		0
#define	MTRR_TYPE_WB		6

/* Stage 2 covers a 39-bit IPA space with a 3-level table. */
#define	VMM_IPA_BITS		39
#define	VMM_IPA_SIZE		(1UL << VMM_IPA_BITS)

struct vm;
struct vcpu;
struct vm_mem;
struct vm_vgic_descr;

/* As vmm_drv_mmio_cb_t: (arg, write, gpa, bytes, value). */
typedef int (*mmio_handler_t)(void *, bool, uint64_t, int, uint64_t *);

enum vm_irq_op {
	VM_IRQ_ASSERT,
	VM_IRQ_DEASSERT,
	VM_IRQ_PULSE,
};

enum vcpu_state {
	VCPU_IDLE,
	VCPU_FROZEN,
	VCPU_RUNNING,
	VCPU_SLEEPING,
};

enum vcpu_ustate {
	VU_INIT = 0,	/* initialized but has not yet attempted to run */
	VU_RUN,		/* running in guest context */
	VU_IDLE,	/* idle */
	VU_EMU_KERN,	/* emulation performed in-kernel */
	VU_EMU_USER,	/* emulation performed in userspace */
	VU_SCHED,	/* off-cpu for interrupt, preempt, lock contention */
	VU_MAX
};

#define	VMM_KSTAT_CLASS	"misc"

int vmm_mod_load(void);
void vmm_mod_unload(void);

int vm_create(uint64_t, struct vm **);
void vm_destroy(struct vm *);
uint16_t vm_get_maxcpus(struct vm *);
struct vcpu *vm_vcpu(struct vm *, int);
struct vcpu *vm_alloc_vcpu(struct vm *, int);
void vm_vcpu_alloc_block(struct vm *);
void vm_vcpu_alloc_unblock(struct vm *);
struct vm *vcpu_vm(struct vcpu *);
int vcpu_vcpuid(struct vcpu *);

struct vm_mem *vm_mem_alloc(struct vmspace *, bool);
void vm_mem_free(struct vm_mem *);
struct vm_mem *vm_get_mem(struct vm *);
int vm_alloc_memseg(struct vm *, int, size_t, bool);
void vm_free_memseg(struct vm *, int);
int vm_get_memseg(struct vm *, int, size_t *, bool *, vm_object_t **);
int vm_mmap_memseg(struct vm *, uint64_t, int, uintptr_t, size_t, int, int);
int vm_munmap_memseg(struct vm *, uint64_t, size_t);
int vm_mmap_getnext(struct vm *, uint64_t *, int *, uintptr_t *, size_t *,
    int *, int *);
bool vm_mem_allocated(struct vcpu *, uint64_t);
int vm_mmio_hook(struct vm *, uint64_t, uint32_t, mmio_handler_t, void *,
    void **);
int vm_mmio_unhook(struct vm *, void **);
int vm_mmio_hook_service(struct vm *, uint64_t, bool, int, uint64_t *);

int vm_get_register(struct vcpu *, int, uint64_t *);
int vm_set_register(struct vcpu *, int, uint64_t);
int vm_run(struct vcpu *, const struct vm_entry *);
int vm_suspend(struct vm *, enum vm_suspend_how, int);
int vm_activate_cpu(struct vcpu *);
int vm_vcpu_power_on(struct vm *, int, uint64_t, uint64_t);
int vm_vcpu_power_state(struct vm *, int, uint32_t *);
void vm_vcpu_power_off(struct vcpu *);
uint32_t vm_get_run_state(struct vcpu *);
int vm_set_run_state(struct vcpu *, uint32_t);
uint_t vm_get_stats(struct vcpu *, uint64_t *, uint_t);
const char *vm_get_stat_name(uint_t);
struct vm_exit *vm_exitinfo(struct vcpu *);
bool vcpu_entry_bailout_checks(struct vcpu *, uint64_t);
void vcpu_notify_event(struct vcpu *);
int vm_vgic_attach(struct vm *, const struct vm_vgic_descr *);
int vm_vgic_irq(struct vm *, uint32_t, enum vm_irq_op);
int vm_vgic_msi(struct vm *, uint64_t, uint64_t);

int vcpu_set_state(struct vcpu *, enum vcpu_state, bool);
enum vcpu_state vcpu_get_state(struct vcpu *, int *);
void vcpu_ustate_change(struct vcpu *, enum vcpu_ustate);

struct vmspace *vm_get_vmspace(struct vm *);
struct vm_client *vm_get_vmclient(struct vcpu *);

/*
 * The arm64 backend.  Each VM has one instance (vminit) and each vCPU one
 * context (vcpu_init); vmm.c passes these back as opaque cookies.
 */
int vmm_arm64_init(void);
void vmm_arm64_cleanup(void);
void *vmm_arm64_vminit(struct vm *);
void vmm_arm64_vmcleanup(void *);
void *vmm_arm64_vcpu_init(void *, struct vcpu *, int);
void vmm_arm64_vcpu_cleanup(void *);
void vmm_arm64_power_on(void *, uint64_t, uint64_t);
int vmm_arm64_run(void *, uint64_t);
int vmm_arm64_getreg(void *, int, uint64_t *);
int vmm_arm64_setreg(void *, int, uint64_t);
int vmm_arm64_mmio_fulfill(void *, const struct vm_mmio *);
void vmm_arm64_mmio_discard(void *);
bool vmm_arm64_mmio_pending(void *, struct vm_exit *);
int vmm_arm64_exec_fault(void *, vm_client_t *, uint64_t);
bool vmm_arm64_wfi_deadline(void *, hrtime_t *, bool *);
bool vmm_arm64_wfi_wake(void *);
int vmm_arm64_vgic_attach(void *, const struct vm_vgic_descr *);
int vmm_arm64_vgic_irq(void *, uint32_t, enum vm_irq_op);
int vmm_arm64_vgic_msi(void *, uint64_t, uint64_t);
uint_t vmm_arm64_stats(void *, uint64_t *, uint_t);
const char *vmm_arm64_stat_name(uint_t);

/* Stage-2 page table entries (vmm_s2pt.c) */
bool vmm_s2pt_enable_exec(uint64_t *, pfn_t);

#ifdef _SYS_THREAD_H
static __inline bool
vcpu_should_yield(void)
{
	return (curthread->t_astflag != 0 || CPU->cpu_runrun != 0);
}
#endif

#ifdef __cplusplus
}
#endif

#endif /* _SYS_VMM_KERNEL_H */
