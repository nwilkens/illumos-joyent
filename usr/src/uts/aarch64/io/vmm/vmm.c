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
 * VM and vCPU core for arm64 guests.  This follows the structure of the x86
 * vmm.c (vCPU states, suspend, memory segments and maps, the VM_RUN loop) for
 * the subset of the interface arm64 implements so far.  Architecture work is
 * done by the backend in arm64/.
 *
 * Every vCPU has a thread in VM_RUN from the start, as on x86.  A vCPU whose
 * run_state is not VRS_RUN sleeps in vm_handle_run_state() until a PSCI
 * CPU_ON from another vCPU (vm_vcpu_power_on()) makes it VRS_PEND_ON; its own
 * thread then resets it and enters the guest.  run_state is protected by the
 * vCPU lock.  Only the vCPU's own thread (PSCI CPU_OFF) or an ioctl that holds
 * the vCPU frozen moves it away from VRS_RUN, so the thread may test for
 * VRS_RUN without the lock.  Lock order: a vCPU thread takes another vCPU's
 * lock only while holding no vCPU lock of its own.
 */

#include <sys/types.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kmem.h>
#include <sys/mman.h>
#include <sys/errno.h>
#include <sys/atomic.h>
#include <sys/cpuvar.h>
#include <sys/thread.h>
#include <sys/disp.h>
#include <sys/sysmacros.h>
#include <sys/arm_features.h>
#include <sys/hyp_caps.h>

#include <sys/vmm.h>
#include <sys/vmm_dev.h>
#include <sys/vmm_kernel.h>
#include <sys/vmm_vm.h>

#define	NOCPU	(-1)

struct vcpu {
	kmutex_t	lock;		/* protects state, hostcpu */
	struct vm	*vm;
	int		vcpuid;
	void		*cookie;	/* backend context */
	enum vcpu_state	state;
	kcondvar_t	state_cv;	/* IDLE-transition cv */
	kcondvar_t	vcpu_cv;	/* wakes a vCPU in WFI */
	int		hostcpu;
	bool		reqidle;
	bool		reqconsist;
	bool		reqbarrier;
	struct vm_exit	exitinfo;
	uint64_t	nextpc;
	vm_client_t	*vmclient;
	uint32_t	run_state;	/* enum vcpu_run_state */
	uint64_t	on_pc;		/* entry point for VRS_PEND_ON */
	uint64_t	on_ctxid;	/* x0 for VRS_PEND_ON */

	enum vcpu_ustate ustate;
	hrtime_t	ustate_when;
	uint64_t	ustate_total[VU_MAX];
};

#define	vcpu_lock(v)		mutex_enter(&((v)->lock))
#define	vcpu_unlock(v)		mutex_exit(&((v)->lock))
#define	vcpu_assert_locked(v)	ASSERT(MUTEX_HELD(&((v)->lock)))

struct vm {
	void		*cookie;		/* backend data */
	vcpuset_t	active_cpus;
	vcpuset_t	debug_cpus;
	int		suspend_how;
	int		suspend_source;
	hrtime_t	suspend_when;
	hrtime_t	boot_hrtime;
	struct vm_mem	*mem;
	struct vmspace	*vmspace;
	kmutex_t	vcpu_alloc_lock;
	struct vcpu	**vcpu;
	uint16_t	maxcpus;
};

uint_t vmm_maxcpus = VM_MAXCPU;

static int vmm_initialized;

static void vcpu_notify_event_locked(struct vcpu *);

int
vmm_mod_load(void)
{
	int err;

	VERIFY0(vmm_initialized);

	/*
	 * The world switch assumes VHE on every CPU, and stage-2 mappings
	 * rely on FWB to keep guests from reading DRAM behind dirty host lines.
	 */
	if (!hyp_vhe_all_cpus() ||
	    !has_arm_feature(arm_features, ARM_FEAT_S2FWB))
		return (ENXIO);

	if (!vmm_vm_init())
		return (ENXIO);
	if ((err = vmm_arm64_init()) != 0) {
		vmm_vm_fini();
		return (err);
	}
	vmm_initialized = 1;
	return (0);
}

void
vmm_mod_unload(void)
{
	VERIFY3S(vmm_initialized, ==, 1);
	vmm_arm64_cleanup();
	vmm_vm_fini();
	vmm_initialized = 0;
}

static struct vcpu *
vcpu_alloc(struct vm *vm, int vcpuid)
{
	struct vcpu *vcpu;

	ASSERT(MUTEX_HELD(&vm->vcpu_alloc_lock));
	ASSERT3S(vcpuid, >=, 0);
	ASSERT3S(vcpuid, <, vm->maxcpus);

	vcpu = kmem_zalloc(sizeof (*vcpu), KM_SLEEP);
	mutex_init(&vcpu->lock, NULL, MUTEX_ADAPTIVE, NULL);
	cv_init(&vcpu->state_cv, NULL, CV_DEFAULT, NULL);
	cv_init(&vcpu->vcpu_cv, NULL, CV_DEFAULT, NULL);
	vcpu->vm = vm;
	vcpu->vcpuid = vcpuid;
	vcpu->state = VCPU_IDLE;
	vcpu->hostcpu = NOCPU;
	vcpu->vmclient = vmspace_client_alloc(vm->vmspace);
	vcpu->ustate = VU_INIT;
	vcpu->ustate_when = gethrtime();
	vcpu->run_state = (vcpuid == 0) ? VRS_RUN : VRS_HALT;
	vcpu->cookie = vmm_arm64_vcpu_init(vm->cookie, vcpu, vcpuid);
	return (vcpu);
}

static void
vcpu_free(struct vcpu *vcpu)
{
	vmm_arm64_vcpu_cleanup(vcpu->cookie);
	vmc_destroy(vcpu->vmclient);
	cv_destroy(&vcpu->vcpu_cv);
	cv_destroy(&vcpu->state_cv);
	mutex_destroy(&vcpu->lock);
	kmem_free(vcpu, sizeof (*vcpu));
}

/*
 * Look up a vCPU by ID, allocating it if this is the first reference to it.
 * Returns NULL if the ID is out of range.
 */
struct vcpu *
vm_alloc_vcpu(struct vm *vm, int vcpuid)
{
	struct vcpu *vcpu;

	if (vcpuid < 0 || vcpuid >= vm->maxcpus)
		return (NULL);

	vcpu = vm->vcpu[vcpuid];
	if (vcpu != NULL)
		return (vcpu);

	mutex_enter(&vm->vcpu_alloc_lock);
	vcpu = vm->vcpu[vcpuid];
	if (vcpu == NULL) {
		vcpu = vcpu_alloc(vm, vcpuid);
		/* Fully construct the vCPU before vm_vcpu() can see it. */
		membar_producer();
		vm->vcpu[vcpuid] = vcpu;
	}
	mutex_exit(&vm->vcpu_alloc_lock);
	return (vcpu);
}

void
vm_vcpu_alloc_block(struct vm *vm)
{
	mutex_enter(&vm->vcpu_alloc_lock);
}

void
vm_vcpu_alloc_unblock(struct vm *vm)
{
	mutex_exit(&vm->vcpu_alloc_lock);
}

struct vcpu *
vm_vcpu(struct vm *vm, int vcpuid)
{
	if (vcpuid < 0 || vcpuid >= vm->maxcpus)
		return (NULL);
	return (vm->vcpu[vcpuid]);
}

struct vm *
vcpu_vm(struct vcpu *vcpu)
{
	return (vcpu->vm);
}

int
vcpu_vcpuid(struct vcpu *vcpu)
{
	return (vcpu->vcpuid);
}

uint16_t
vm_get_maxcpus(struct vm *vm)
{
	return (vm->maxcpus);
}

struct vm_exit *
vm_exitinfo(struct vcpu *vcpu)
{
	return (&vcpu->exitinfo);
}

int
vm_create(uint64_t flags, struct vm **retvm)
{
	struct vm *vm;
	struct vmspace *vmspace;

	if (vmm_initialized == 0)
		return (ENXIO);
	if ((flags & ~(uint64_t)VCF_RESERVOIR_MEM) != 0)
		return (ENOTSUP);

	vmspace = vmspace_alloc(VMM_IPA_SIZE - 1);
	if (vmspace == NULL)
		return (ENOMEM);

	vm = kmem_zalloc(sizeof (*vm), KM_SLEEP);
	vm->vmspace = vmspace;
	vm->mem = vm_mem_alloc(vmspace, (flags & VCF_RESERVOIR_MEM) == 0);
	vm->maxcpus = MIN(MAX(vmm_maxcpus, 1), VM_MAXCPU);
	mutex_init(&vm->vcpu_alloc_lock, NULL, MUTEX_DEFAULT, NULL);
	vm->vcpu = kmem_zalloc(sizeof (struct vcpu *) * vm->maxcpus,
	    KM_SLEEP);
	vcpuset_zero(&vm->active_cpus);
	vcpuset_zero(&vm->debug_cpus);
	vm->boot_hrtime = gethrtime();
	vm->cookie = vmm_arm64_vminit(vm);

	*retvm = vm;
	return (0);
}

void
vm_destroy(struct vm *vm)
{
	for (uint_t i = 0; i < vm->maxcpus; i++) {
		if (vm->vcpu[i] != NULL) {
			vcpu_free(vm->vcpu[i]);
			vm->vcpu[i] = NULL;
		}
	}
	vmm_arm64_vmcleanup(vm->cookie);
	vm->cookie = NULL;

	vm_mem_free(vm->mem);
	vmspace_destroy(vm->vmspace);
	kmem_free(vm->vcpu, sizeof (struct vcpu *) * vm->maxcpus);
	mutex_destroy(&vm->vcpu_alloc_lock);
	kmem_free(vm, sizeof (*vm));
}

int
vm_get_register(struct vcpu *vcpu, int reg, uint64_t *retval)
{
	if (reg < 0 || reg >= VM_REG_LAST)
		return (EINVAL);
	if (reg == VM_REG_GUEST_PC) {
		*retval = vcpu->nextpc;
		return (0);
	}
	return (vmm_arm64_getreg(vcpu->cookie, reg, retval));
}

int
vm_set_register(struct vcpu *vcpu, int reg, uint64_t val)
{
	int error;

	if (reg < 0 || reg >= VM_REG_LAST)
		return (EINVAL);
	error = vmm_arm64_setreg(vcpu->cookie, reg, val);
	if (error == 0 && reg == VM_REG_GUEST_PC)
		vcpu->nextpc = val;
	return (error);
}

static int
vcpu_set_state_locked(struct vcpu *vcpu, enum vcpu_state newstate,
    bool from_idle)
{
	bool error;

	vcpu_assert_locked(vcpu);

	/*
	 * State transitions from vmmdev_ioctl() must begin from VCPU_IDLE, so
	 * only one ioctl operates on a vCPU at a time.
	 */
	if (from_idle) {
		while (vcpu->state != VCPU_IDLE) {
			vcpu->reqidle = true;
			vcpu_notify_event_locked(vcpu);
			cv_wait(&vcpu->state_cv, &vcpu->lock);
			vcpu->reqidle = false;
		}
	} else {
		VERIFY3S(vcpu->state, !=, VCPU_IDLE);
	}

	/*
	 * Allowed transitions:
	 * IDLE -> FROZEN -> IDLE
	 * FROZEN -> RUNNING -> FROZEN
	 * FROZEN -> SLEEPING -> FROZEN
	 */
	switch (vcpu->state) {
	case VCPU_IDLE:
	case VCPU_RUNNING:
	case VCPU_SLEEPING:
		error = (newstate != VCPU_FROZEN);
		break;
	case VCPU_FROZEN:
		error = (newstate == VCPU_FROZEN);
		break;
	default:
		error = true;
		break;
	}
	if (error)
		return (EBUSY);

	vcpu->state = newstate;
	vcpu->hostcpu = (newstate == VCPU_RUNNING) ? CPU->cpu_id : NOCPU;
	if (newstate == VCPU_IDLE)
		cv_broadcast(&vcpu->state_cv);
	return (0);
}

int
vcpu_set_state(struct vcpu *vcpu, enum vcpu_state newstate, bool from_idle)
{
	int error;

	vcpu_lock(vcpu);
	error = vcpu_set_state_locked(vcpu, newstate, from_idle);
	vcpu_unlock(vcpu);
	return (error);
}

static void
vcpu_require_state(struct vcpu *vcpu, enum vcpu_state newstate)
{
	VERIFY0(vcpu_set_state(vcpu, newstate, false));
}

static void
vcpu_require_state_locked(struct vcpu *vcpu, enum vcpu_state newstate)
{
	VERIFY0(vcpu_set_state_locked(vcpu, newstate, false));
}

enum vcpu_state
vcpu_get_state(struct vcpu *vcpu, int *hostcpu)
{
	enum vcpu_state state;

	vcpu_lock(vcpu);
	state = vcpu->state;
	if (hostcpu != NULL)
		*hostcpu = vcpu->hostcpu;
	vcpu_unlock(vcpu);
	return (state);
}

/*
 * Make the vCPU leave guest context, or wake it if it is sleeping.
 */
static void
vcpu_notify_event_locked(struct vcpu *vcpu)
{
	if (vcpu->state == VCPU_RUNNING) {
		VERIFY3S(vcpu->hostcpu, !=, NOCPU);
		if (vcpu->hostcpu != CPU->cpu_id)
			poke_cpu(vcpu->hostcpu);
	} else if (vcpu->state == VCPU_SLEEPING) {
		cv_signal(&vcpu->vcpu_cv);
	}
}

void
vcpu_notify_event(struct vcpu *vcpu)
{
	vcpu_lock(vcpu);
	vcpu_notify_event_locked(vcpu);
	vcpu_unlock(vcpu);
}

int
vm_vgic_attach(struct vm *vm, const struct vm_vgic_descr *descr)
{
	return (vmm_arm64_vgic_attach(vm->cookie, descr));
}

int
vm_vgic_irq(struct vm *vm, uint32_t irq, enum vm_irq_op op)
{
	return (vmm_arm64_vgic_irq(vm->cookie, irq, op));
}

int
vm_vgic_msi(struct vm *vm, uint64_t addr, uint64_t msg)
{
	return (vmm_arm64_vgic_msi(vm->cookie, addr, msg));
}

static bool
vm_is_suspended(struct vm *vm, struct vm_exit *vme)
{
	const int how = vm->suspend_how;

	if (how == 0)
		return (false);
	if (vme != NULL) {
		vme->exitcode = VM_EXITCODE_SUSPENDED;
		vme->u.suspended.how = how;
		vme->u.suspended.source = vm->suspend_source;
		vme->u.suspended.when =
		    (uint64_t)MAX(vm->suspend_when - vm->boot_hrtime, 0);
	}
	return (true);
}

int
vm_suspend(struct vm *vm, enum vm_suspend_how how, int source)
{
	if (how <= VM_SUSPEND_NONE || how >= VM_SUSPEND_LAST)
		return (EINVAL);

	/*
	 * suspend_when picks the winner of racing suspends, and suspend_how
	 * is published last so the state is complete when vCPUs see it.
	 */
	const hrtime_t now = gethrtime();
	if (atomic_cas_64((uint64_t *)&vm->suspend_when, 0,
	    (uint64_t)now) != 0)
		return (EALREADY);
	vm->suspend_source = source;
	membar_producer();
	vm->suspend_how = how;

	for (uint_t i = 0; i < vm->maxcpus; i++) {
		struct vcpu *vcpu = vm->vcpu[i];

		if (vcpu == NULL)
			continue;
		vcpu_lock(vcpu);
		if (vcpuset_isset(&vm->active_cpus, i)) {
			if (vcpu->state == VCPU_IDLE ||
			    vcpu->state == VCPU_FROZEN)
				vcpu_ustate_change(vcpu, VU_INIT);
			else
				vcpu_notify_event_locked(vcpu);
		}
		vcpu_unlock(vcpu);
	}
	return (0);
}

int
vm_activate_cpu(struct vcpu *vcpu)
{
	struct vm *vm = vcpu->vm;
	const int vcpuid = vcpu->vcpuid;

	if (vcpuset_isset(&vm->active_cpus, vcpuid))
		return (EBUSY);
	if (vm_is_suspended(vm, NULL))
		return (EBUSY);

	vcpuset_atomic_add(&vm->active_cpus, vcpuid);

	/* The vCPU may have been activated while the VM was suspending. */
	if (vm_is_suspended(vm, NULL))
		return (EBUSY);
	return (0);
}

/*
 * The vCPU that a PSCI call from the guest names, if userspace has activated
 * it.
 */
static struct vcpu *
vm_power_target(struct vm *vm, int vcpuid)
{
	struct vcpu *vcpu = vm_vcpu(vm, vcpuid);

	if (vcpu == NULL || !vcpuset_isset(&vm->active_cpus, vcpuid))
		return (NULL);
	return (vcpu);
}

/*
 * PSCI CPU_ON: start a halted vCPU at pc with x0 set to ctxid.  Returns
 * ENOENT for a vCPU that does not exist, EALREADY if it is running and
 * EINPROGRESS if an earlier CPU_ON has not taken effect yet.
 */
int
vm_vcpu_power_on(struct vm *vm, int vcpuid, uint64_t pc, uint64_t ctxid)
{
	struct vcpu *vcpu = vm_power_target(vm, vcpuid);
	int err = 0;

	if (vcpu == NULL)
		return (ENOENT);

	vcpu_lock(vcpu);
	switch (vcpu->run_state) {
	case VRS_RUN:
		err = EALREADY;
		break;
	case VRS_PEND_ON:
		err = EINPROGRESS;
		break;
	default:
		vcpu->on_pc = pc;
		vcpu->on_ctxid = ctxid;
		vcpu->run_state = VRS_PEND_ON;
		vcpu_notify_event_locked(vcpu);
		break;
	}
	vcpu_unlock(vcpu);
	return (err);
}

/* PSCI AFFINITY_INFO: the run state of a vCPU, or ENOENT. */
int
vm_vcpu_power_state(struct vm *vm, int vcpuid, uint32_t *statep)
{
	struct vcpu *vcpu = vm_power_target(vm, vcpuid);

	if (vcpu == NULL)
		return (ENOENT);
	vcpu_lock(vcpu);
	*statep = vcpu->run_state;
	vcpu_unlock(vcpu);
	return (0);
}

/* PSCI CPU_OFF, from the vCPU's own thread. */
void
vm_vcpu_power_off(struct vcpu *vcpu)
{
	vcpu_lock(vcpu);
	vcpu->run_state = VRS_HALT;
	vcpu_unlock(vcpu);
}

/* VM_GET_RUN_STATE and VM_SET_RUN_STATE, with the vCPU frozen. */
uint32_t
vm_get_run_state(struct vcpu *vcpu)
{
	uint32_t state;

	vcpu_lock(vcpu);
	state = vcpu->run_state;
	vcpu_unlock(vcpu);
	return (state);
}

int
vm_set_run_state(struct vcpu *vcpu, uint32_t state)
{
	if (state != VRS_HALT && state != VRS_RUN)
		return (EINVAL);

	vcpu_lock(vcpu);
	vcpu->run_state = state;
	vcpu_unlock(vcpu);
	return (0);
}

static bool
vcpu_bailout_checks(struct vcpu *vcpu)
{
	struct vm *vm = vcpu->vm;
	struct vm_exit *vme = &vcpu->exitinfo;

	if (vm_is_suspended(vm, vme))
		return (true);
	if (vcpu->reqidle) {
		vme->exitcode = VM_EXITCODE_BOGUS;
		return (true);
	}
	if (vcpu->reqbarrier) {
		vme->exitcode = VM_EXITCODE_BOGUS;
		vcpu->reqbarrier = false;
		return (true);
	}
	if (vcpu->reqconsist) {
		vme->exitcode = VM_EXITCODE_BOGUS;
		vcpu->reqconsist = false;
		return (true);
	}
	if (vcpu_should_yield()) {
		vme->exitcode = VM_EXITCODE_BOGUS;
		return (true);
	}
	if (vcpuset_isset(&vm->debug_cpus, vcpu->vcpuid)) {
		vme->exitcode = VM_EXITCODE_BOGUS;
		return (true);
	}
	return (false);
}

/*
 * Called by the backend with interrupts masked, right before guest entry.
 * Returns true, with the exit filled in, if the vCPU must leave instead.
 */
bool
vcpu_entry_bailout_checks(struct vcpu *vcpu, uint64_t pc)
{
	if (vcpu_bailout_checks(vcpu)) {
		struct vm_exit *vme = &vcpu->exitinfo;

		vme->pc = pc;
		vme->inst_length = 0;
		return (true);
	}
	return (false);
}

#define	VEC_MASK_FLAGS	(VEC_FLAG_EXIT_CONSISTENT)
#define	VEC_MASK_CMD	(~VEC_MASK_FLAGS)

static int
vm_entry_actions(struct vcpu *vcpu, const struct vm_entry *entry)
{
	const uint_t cmd = entry->cmd & VEC_MASK_CMD;
	const uint_t flags = entry->cmd & VEC_MASK_FLAGS;
	int err = 0;

	switch (cmd) {
	case VEC_DEFAULT:
		break;
	case VEC_DISCARD_INSTR:
		vmm_arm64_mmio_discard(vcpu->cookie);
		break;
	case VEC_FULFILL_MMIO:
		err = vmm_arm64_mmio_fulfill(vcpu->cookie, &entry->u.mmio);
		if (err == 0)
			vcpu->nextpc += 4;
		break;
	default:
		return (EINVAL);
	}

	if ((flags & VEC_FLAG_EXIT_CONSISTENT) != 0 && err == 0)
		vcpu->reqconsist = true;
	return (err);
}

static int
vm_handle_paging(struct vcpu *vcpu)
{
	const struct vm_exit *vme = &vcpu->exitinfo;
	int err;

	if (vme->u.paging.fault_type == PROT_EXEC) {
		err = vmm_arm64_exec_fault(vcpu->cookie, vcpu->vmclient,
		    vme->u.paging.gpa);
	} else {
		err = vmc_fault(vcpu->vmclient, vme->u.paging.gpa,
		    vme->u.paging.fault_type);
	}
	return (err != 0 ? -1 : 0);
}

/*
 * Offer an MMIO exit to an in-kernel hook.  Returns -1 to send the exit to
 * userspace instead.
 */
static int
vm_handle_mmio_hook(struct vcpu *vcpu)
{
	struct vm_mmio mmio = vcpu->exitinfo.u.mmio;

	if (vm_mmio_hook_service(vcpu->vm, mmio.gpa, mmio.read == 0,
	    mmio.bytes, &mmio.data) != 0)
		return (-1);
	VERIFY0(vmm_arm64_mmio_fulfill(vcpu->cookie, &mmio));
	vcpu->nextpc += 4;
	return (0);
}

/*
 * Wait until the vCPU is powered on.  A pending CPU_ON resets the vCPU here,
 * on its own thread, which owns its register state.  Returns -1, with the
 * exit filled in, if the vCPU must leave for userspace first.
 */
static int
vm_handle_run_state(struct vcpu *vcpu)
{
	struct vm_exit *vme = &vcpu->exitinfo;
	int err = 0;

	vcpu_lock(vcpu);
	for (;;) {
		if (vcpu->run_state == VRS_PEND_ON) {
			vmm_arm64_power_on(vcpu->cookie, vcpu->on_pc,
			    vcpu->on_ctxid);
			vcpu->nextpc = vcpu->on_pc;
			vcpu->run_state = VRS_RUN;
		}
		if (vcpu->run_state == VRS_RUN)
			break;
		if (vcpu_bailout_checks(vcpu)) {
			vme->pc = vcpu->nextpc;
			vme->inst_length = 0;
			err = -1;
			break;
		}
		vcpu_ustate_change(vcpu, VU_IDLE);
		vcpu_require_state_locked(vcpu, VCPU_SLEEPING);
		(void) cv_wait_sig(&vcpu->vcpu_cv, &vcpu->lock);
		vcpu_require_state_locked(vcpu, VCPU_FROZEN);
		vcpu_ustate_change(vcpu, VU_EMU_KERN);
	}
	vcpu_unlock(vcpu);
	return (err);
}

/*
 * Reasons for a vCPU in WFI to stop sleeping, other than its timer.  WFI may
 * complete early, so the guest is simply resumed or the exit is reported by
 * the next entry's bailout checks.
 */
static bool
vcpu_sleep_bailout(struct vcpu *vcpu)
{
	return (vm_is_suspended(vcpu->vm, NULL) || vcpu->reqidle ||
	    vcpu->reqbarrier || vcpu->reqconsist || vcpu_should_yield() ||
	    vcpuset_isset(&vcpu->vm->debug_cpus, vcpu->vcpuid));
}

/*
 * The guest executed WFI.  Sleep until a guest timer expires or, with a vGIC,
 * until an interrupt the guest would take is pending.  Without a vGIC only an
 * enabled, unmasked timer can end the wait; returns -1 if none is armed, for
 * userspace to decide.  An injector changes the vGIC state before it takes
 * the vCPU lock to notify, so the check under the lock cannot miss a wakeup.
 */
static int
vm_handle_wfi(struct vcpu *vcpu)
{
	hrtime_t deadline;
	bool timed, vgic;

	timed = vmm_arm64_wfi_deadline(vcpu->cookie, &deadline, &vgic);
	if (!timed && !vgic)
		return (-1);

	vcpu_lock(vcpu);
	vcpu_ustate_change(vcpu, VU_IDLE);
	while (!vcpu_sleep_bailout(vcpu) &&
	    (!timed || gethrtime() < deadline) &&
	    !(vgic && vmm_arm64_wfi_wake(vcpu->cookie))) {
		int ret;

		vcpu_require_state_locked(vcpu, VCPU_SLEEPING);
		if (timed) {
			ret = cv_timedwait_sig_hrtime(&vcpu->vcpu_cv,
			    &vcpu->lock, deadline);
		} else {
			ret = cv_wait_sig(&vcpu->vcpu_cv, &vcpu->lock);
		}
		vcpu_require_state_locked(vcpu, VCPU_FROZEN);
		if (ret == 0)
			break;
	}
	vcpu_ustate_change(vcpu, VU_EMU_KERN);
	vcpu_unlock(vcpu);
	return (0);
}

/*
 * Returns -1 after an exit for userspace, which is in the vCPU's exitinfo, or
 * an errno.
 */
int
vm_run(struct vcpu *vcpu, const struct vm_entry *entry)
{
	struct vm *vm = vcpu->vm;
	struct vm_exit *vme = &vcpu->exitinfo;
	int error;

	if (!vcpuset_isset(&vm->active_cpus, vcpu->vcpuid))
		return (EINVAL);

	vcpu_ustate_change(vcpu, VU_EMU_KERN);

	error = vm_entry_actions(vcpu, entry);
	if (error != 0)
		goto exit;

	for (;;) {
		if (vcpu->run_state != VRS_RUN) {
			error = vm_handle_run_state(vcpu);
			if (error != 0)
				break;
		}
		if (vmm_arm64_mmio_pending(vcpu->cookie, vme)) {
			error = -1;
			break;
		}

		kpreempt_disable();
		vcpu_require_state(vcpu, VCPU_RUNNING);
		error = vmm_arm64_run(vcpu->cookie, vcpu->nextpc);
		vcpu_require_state(vcpu, VCPU_FROZEN);
		kpreempt_enable();

		if (error != 0)
			break;
		vcpu->nextpc = vme->pc + vme->inst_length;

		switch (vme->exitcode) {
		case VM_EXITCODE_PAGING:
			error = vm_handle_paging(vcpu);
			break;
		case VM_EXITCODE_WFI:
			error = vm_handle_wfi(vcpu);
			break;
		case VM_EXITCODE_MMIO:
			error = vm_handle_mmio_hook(vcpu);
			break;
		case VM_EXITCODE_BOGUS:
			/* After PSCI CPU_OFF, wait in vm_handle_run_state(). */
			error = (vcpu->run_state == VRS_RUN) ? -1 : 0;
			break;
		default:
			error = -1;
			break;
		}
		if (error != 0)
			break;
	}

exit:
	vcpu_ustate_change(vcpu,
	    vm_is_suspended(vm, NULL) ? VU_INIT : VU_EMU_USER);
	return (error);
}

uint_t
vm_get_stats(struct vcpu *vcpu, uint64_t *buf, uint_t nbuf)
{
	return (vmm_arm64_stats(vcpu->cookie, buf, nbuf));
}

const char *
vm_get_stat_name(uint_t idx)
{
	return (vmm_arm64_stat_name(idx));
}

void
vcpu_ustate_change(struct vcpu *vcpu, enum vcpu_ustate ustate)
{
	const hrtime_t now = gethrtime();

	ASSERT3S(ustate, <, VU_MAX);
	ASSERT3S(ustate, >=, VU_INIT);

	if (ustate == vcpu->ustate)
		return;

	vcpu->ustate_total[vcpu->ustate] += now - vcpu->ustate_when;
	membar_producer();
	vcpu->ustate_when = now;
	vcpu->ustate = ustate;
}

struct vmspace *
vm_get_vmspace(struct vm *vm)
{
	return (vm->vmspace);
}

struct vm_mem *
vm_get_mem(struct vm *vm)
{
	return (vm->mem);
}

struct vm_client *
vm_get_vmclient(struct vcpu *vcpu)
{
	return (vcpu->vmclient);
}
