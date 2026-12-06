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
 * ioctls on /dev/vmm/<name> for arm64 guests, with the VM locking and devmem
 * offsets they use.
 */

#include <sys/types.h>
#include <sys/conf.h>
#include <sys/cpuvar.h>
#include <sys/ioccom.h>
#include <sys/stat.h>
#include <sys/vmsystm.h>
#include <sys/ddi.h>
#include <sys/mkdev.h>
#include <sys/sunddi.h>
#include <sys/fs/dv_node.h>
#include <sys/id_space.h>
#include <sys/fs/sdev_plugin.h>
#include <sys/modctl.h>
#include <sys/policy.h>
#include <sys/zone.h>

#include <sys/vmm.h>
#include <sys/vmm_kernel.h>
#include <sys/vmm_dev.h>
#include <sys/vmm_impl.h>
#include <sys/vmm_vm.h>
#include <sys/vmm_reservoir.h>

#include "vmm_sol_dev.h"

/*
 * Memory segments are mapped by mmap(2) of the instance device at an offset
 * above the guest physical space; VM_DEVMEM_GETOFFSET reports it.
 */
static vmm_devmem_entry_t *
vmmdev_devmem_find(vmm_softc_t *sc, int segid)
{
	list_t *dl = &sc->vmm_devmem_list;

	for (vmm_devmem_entry_t *ent = list_head(dl); ent != NULL;
	    ent = list_next(dl, ent)) {
		if (ent->vde_segid == segid)
			return (ent);
	}
	return (NULL);
}

static int
vmmdev_get_memseg(vmm_softc_t *sc, struct vm_memseg *mseg)
{
	vmm_devmem_entry_t *de;
	bool sysmem;
	int error;

	error = vm_get_memseg(sc->vmm_vm, mseg->segid, &mseg->len, &sysmem,
	    NULL);
	bzero(mseg->name, sizeof (mseg->name));
	if (error != 0 || mseg->len == 0)
		return (error);

	if (!sysmem && (de = vmmdev_devmem_find(sc, mseg->segid)) != NULL)
		(void) strlcpy(mseg->name, de->vde_name, sizeof (mseg->name));
	return (0);
}

static int
vmmdev_devmem_create(vmm_softc_t *sc, struct vm_memseg *mseg)
{
	vmm_devmem_entry_t *entry;
	off_t map_offset;

	if (list_is_empty(&sc->vmm_devmem_list)) {
		map_offset = VM_DEVMEM_START;
	} else {
		entry = list_tail(&sc->vmm_devmem_list);
		if (sum_overflows_off(entry->vde_off, (off_t)entry->vde_len))
			return (ERANGE);
		map_offset = entry->vde_off + (off_t)entry->vde_len;
	}

	entry = kmem_zalloc(sizeof (*entry), KM_SLEEP);
	entry->vde_segid = mseg->segid;
	entry->vde_len = mseg->len;
	entry->vde_off = map_offset;
	(void) strlcpy(entry->vde_name, mseg->name, sizeof (entry->vde_name));
	list_insert_tail(&sc->vmm_devmem_list, entry);
	return (0);
}

bool
vmmdev_devmem_segid(vmm_softc_t *sc, off_t off, off_t len, int *segidp,
    off_t *map_offp)
{
	list_t *dl = &sc->vmm_devmem_list;

	VERIFY(off >= VM_DEVMEM_START);

	if (sum_overflows_off(off, len))
		return (false);
	const off_t map_end = off + len;

	for (vmm_devmem_entry_t *de = list_head(dl); de != NULL;
	    de = list_next(dl, de)) {
		const off_t item_end = de->vde_off + de->vde_len;

		if (de->vde_off <= off && item_end >= map_end) {
			*segidp = de->vde_segid;
			*map_offp = off - de->vde_off;
			return (true);
		}
	}
	return (false);
}

void
vmmdev_devmem_purge(vmm_softc_t *sc)
{
	vmm_devmem_entry_t *entry;

	while ((entry = list_remove_head(&sc->vmm_devmem_list)) != NULL)
		kmem_free(entry, sizeof (*entry));
}

static int
vmmdev_alloc_memseg(vmm_softc_t *sc, struct vm_memseg *mseg)
{
	int error;

	mseg->name[sizeof (mseg->name) - 1] = '\0';
	error = vm_alloc_memseg(sc->vmm_vm, mseg->segid, mseg->len,
	    VM_MEMSEG_NAME(mseg) == NULL);
	if (error == 0) {
		error = vmmdev_devmem_create(sc, mseg);
		if (error != 0)
			vm_free_memseg(sc->vmm_vm, mseg->segid);
	}
	return (error);
}

/*
 * Locking: an operation on one vCPU freezes that vCPU; operations that change
 * the memory map take the write lock, which freezes every vCPU and excludes
 * readers; other VM-wide operations take the read lock.
 */
void
vcpu_lock_one(struct vcpu *vcpu)
{
	/* With from_idle set this blocks rather than fails. */
	VERIFY0(vcpu_set_state(vcpu, VCPU_FROZEN, true));
}

void
vcpu_unlock_one(struct vcpu *vcpu)
{
	VERIFY3U(vcpu_get_state(vcpu, NULL), ==, VCPU_FROZEN);
	VERIFY0(vcpu_set_state(vcpu, VCPU_IDLE, false));
}

void
vmm_read_lock(vmm_softc_t *sc)
{
	rw_enter(&sc->vmm_rwlock, RW_READER);
}

void
vmm_read_unlock(vmm_softc_t *sc)
{
	rw_exit(&sc->vmm_rwlock);
}

/* The write lock also revokes vmm_drv leases, which hold the read lock. */
void
vmm_write_lock(vmm_softc_t *sc)
{
	struct vm *vm = sc->vmm_vm;
	const int maxcpus = vm_get_maxcpus(vm);

	vm_vcpu_alloc_block(vm);
	for (int vcpuid = 0; vcpuid < maxcpus; vcpuid++) {
		struct vcpu *vcpu = vm_vcpu(vm, vcpuid);

		if (vcpu != NULL)
			vcpu_lock_one(vcpu);
	}
	vmm_lease_block(sc);
	rw_enter(&sc->vmm_rwlock, RW_WRITER);
}

void
vmm_write_unlock(vmm_softc_t *sc)
{
	struct vm *vm = sc->vmm_vm;
	const int maxcpus = vm_get_maxcpus(vm);

	VERIFY(rw_write_held(&sc->vmm_rwlock));
	vmm_lease_unblock(sc);
	rw_exit(&sc->vmm_rwlock);
	for (int vcpuid = 0; vcpuid < maxcpus; vcpuid++) {
		struct vcpu *vcpu = vm_vcpu(vm, vcpuid);

		if (vcpu != NULL)
			vcpu_unlock_one(vcpu);
	}
	vm_vcpu_alloc_unblock(vm);
}

int
vmmdev_do_ioctl(vmm_softc_t *sc, int cmd, intptr_t arg, int md, int *rvalp)
{
	void *datap = (void *)arg;
	struct vcpu *vcpu = NULL;
	int error = 0, vcpuid;
	enum vm_lock_type {
		LOCK_NONE = 0,
		LOCK_VCPU,
		LOCK_READ_HOLD,
		LOCK_WRITE_HOLD
	} lock_type = LOCK_NONE;

	switch (cmd) {
	case VM_RUN:
	case VM_GET_REGISTER:
	case VM_SET_REGISTER:
	case VM_ACTIVATE_CPU:
	case VM_GET_RUN_STATE:
	case VM_SET_RUN_STATE:
	case VM_STATS_IOC:
		/*
		 * The caller can change the vCPU ID in its struct after this
		 * copyin, so only the vCPU looked up here may be used.
		 */
		if (ddi_copyin(datap, &vcpuid, sizeof (vcpuid), md) != 0)
			return (EFAULT);
		vcpu = vm_alloc_vcpu(sc->vmm_vm, vcpuid);
		if (vcpu == NULL)
			return (EINVAL);
		vcpu_lock_one(vcpu);
		lock_type = LOCK_VCPU;
		break;
	case VM_ALLOC_MEMSEG:
	case VM_MMAP_MEMSEG:
	case VM_MUNMAP_MEMSEG:
	case VM_ATTACH_VGIC:
		vmm_write_lock(sc);
		lock_type = LOCK_WRITE_HOLD;
		break;
	case VM_GET_MEMSEG:
	case VM_MMAP_GETNEXT:
	case VM_DEVMEM_GETOFFSET:
	case VM_ASSERT_IRQ:
	case VM_DEASSERT_IRQ:
	case VM_PULSE_IRQ:
	case VM_RAISE_MSI:
		vmm_read_lock(sc);
		lock_type = LOCK_READ_HOLD;
		break;
	default:
		break;
	}

	switch (cmd) {
	case VM_RUN: {
		struct vm_entry entry;

		if (ddi_copyin(datap, &entry, sizeof (entry), md) != 0) {
			error = EFAULT;
			break;
		}
		error = vm_run(vcpu, &entry);
		/*
		 * A negative return means an exit for userspace, described by
		 * the vCPU's exitinfo.
		 */
		ASSERT(error != 0);
		if (error < 0) {
			error = 0;
			if (ddi_copyout(vm_exitinfo(vcpu), entry.exit_data,
			    sizeof (struct vm_exit), md) != 0)
				error = EFAULT;
		}
		break;
	}
	case VM_GET_REGISTER: {
		struct vm_register vmreg;

		if (ddi_copyin(datap, &vmreg, sizeof (vmreg), md) != 0) {
			error = EFAULT;
			break;
		}
		error = vm_get_register(vcpu, vmreg.regnum, &vmreg.regval);
		if (error == 0 &&
		    ddi_copyout(&vmreg, datap, sizeof (vmreg), md) != 0)
			error = EFAULT;
		break;
	}
	case VM_SET_REGISTER: {
		struct vm_register vmreg;

		if (ddi_copyin(datap, &vmreg, sizeof (vmreg), md) != 0) {
			error = EFAULT;
			break;
		}
		error = vm_set_register(vcpu, vmreg.regnum, vmreg.regval);
		break;
	}
	case VM_ACTIVATE_CPU:
		error = vm_activate_cpu(vcpu);
		break;
	case VM_GET_RUN_STATE: {
		struct vm_run_state vrs;

		bzero(&vrs, sizeof (vrs));
		vrs.vcpuid = vcpuid;
		vrs.state = vm_get_run_state(vcpu);
		if (ddi_copyout(&vrs, datap, sizeof (vrs), md) != 0)
			error = EFAULT;
		break;
	}
	case VM_SET_RUN_STATE: {
		struct vm_run_state vrs;

		if (ddi_copyin(datap, &vrs, sizeof (vrs), md) != 0) {
			error = EFAULT;
			break;
		}
		error = vm_set_run_state(vcpu, vrs.state);
		break;
	}
	case VM_GET_TOPOLOGY: {
		struct vm_cpu_topology tu;

		bzero(&tu, sizeof (tu));
		tu.maxcpus = vm_get_maxcpus(sc->vmm_vm);
		tu.sockets = 1;
		tu.cores = tu.maxcpus;
		tu.threads = 1;
		if (ddi_copyout(&tu, datap, sizeof (tu), md) != 0)
			error = EFAULT;
		break;
	}
	case VM_STATS_IOC: {
		struct vm_stats *vmstats;

		/* The statistics fit in the first buffer. */
		vmstats = kmem_zalloc(sizeof (*vmstats), KM_SLEEP);
		if (ddi_copyin(datap, vmstats, sizeof (*vmstats), md) != 0) {
			kmem_free(vmstats, sizeof (*vmstats));
			error = EFAULT;
			break;
		}
		if (vmstats->index != 0) {
			kmem_free(vmstats, sizeof (*vmstats));
			error = ENOENT;
			break;
		}
		hrt2tv(gethrtime(), &vmstats->tv);
		bzero(vmstats->statbuf, sizeof (vmstats->statbuf));
		vmstats->num_entries = (int)vm_get_stats(vcpu,
		    vmstats->statbuf, MAX_VM_STATS);
		if (ddi_copyout(vmstats, datap, sizeof (*vmstats), md) != 0)
			error = EFAULT;
		kmem_free(vmstats, sizeof (*vmstats));
		break;
	}
	case VM_STAT_DESC: {
		struct vm_stat_desc statdesc;
		const char *name;

		if (ddi_copyin(datap, &statdesc, sizeof (statdesc), md) != 0) {
			error = EFAULT;
			break;
		}
		if (statdesc.index < 0 ||
		    (name = vm_get_stat_name((uint_t)statdesc.index)) == NULL) {
			error = EINVAL;
			break;
		}
		bzero(statdesc.desc, sizeof (statdesc.desc));
		(void) strlcpy(statdesc.desc, name, sizeof (statdesc.desc));
		if (ddi_copyout(&statdesc, datap, sizeof (statdesc), md) != 0)
			error = EFAULT;
		break;
	}
	case VM_ALLOC_MEMSEG: {
		struct vm_memseg vmseg;

		if (ddi_copyin(datap, &vmseg, sizeof (vmseg), md) != 0) {
			error = EFAULT;
			break;
		}
		error = vmmdev_alloc_memseg(sc, &vmseg);
		break;
	}
	case VM_GET_MEMSEG: {
		struct vm_memseg vmseg;

		if (ddi_copyin(datap, &vmseg, sizeof (vmseg), md) != 0) {
			error = EFAULT;
			break;
		}
		error = vmmdev_get_memseg(sc, &vmseg);
		if (error == 0 &&
		    ddi_copyout(&vmseg, datap, sizeof (vmseg), md) != 0)
			error = EFAULT;
		break;
	}
	case VM_MMAP_MEMSEG: {
		struct vm_memmap mm;

		if (ddi_copyin(datap, &mm, sizeof (mm), md) != 0) {
			error = EFAULT;
			break;
		}
		if (mm.segoff < 0) {
			error = EINVAL;
			break;
		}
		error = vm_mmap_memseg(sc->vmm_vm, mm.gpa, mm.segid,
		    (uintptr_t)mm.segoff, mm.len, mm.prot, mm.flags);
		break;
	}
	case VM_MUNMAP_MEMSEG: {
		struct vm_munmap mu;

		if (ddi_copyin(datap, &mu, sizeof (mu), md) != 0) {
			error = EFAULT;
			break;
		}
		error = vm_munmap_memseg(sc->vmm_vm, mu.gpa, mu.len);
		break;
	}
	case VM_MMAP_GETNEXT: {
		struct vm_memmap mm;
		uintptr_t segoff = 0;

		if (ddi_copyin(datap, &mm, sizeof (mm), md) != 0) {
			error = EFAULT;
			break;
		}
		error = vm_mmap_getnext(sc->vmm_vm, &mm.gpa, &mm.segid,
		    &segoff, &mm.len, &mm.prot, &mm.flags);
		mm.segoff = (int64_t)segoff;
		if (error == 0 &&
		    ddi_copyout(&mm, datap, sizeof (mm), md) != 0)
			error = EFAULT;
		break;
	}
	case VM_DEVMEM_GETOFFSET: {
		struct vm_devmem_offset vdo;
		vmm_devmem_entry_t *de;

		if (ddi_copyin(datap, &vdo, sizeof (vdo), md) != 0) {
			error = EFAULT;
			break;
		}
		de = vmmdev_devmem_find(sc, vdo.segid);
		if (de == NULL) {
			error = ENOENT;
			break;
		}
		vdo.offset = de->vde_off;
		if (ddi_copyout(&vdo, datap, sizeof (vdo), md) != 0)
			error = EFAULT;
		break;
	}
	case VM_ATTACH_VGIC: {
		struct vm_vgic_descr vd;

		if (ddi_copyin(datap, &vd, sizeof (vd), md) != 0) {
			error = EFAULT;
			break;
		}
		error = vm_vgic_attach(sc->vmm_vm, &vd);
		break;
	}
	case VM_ASSERT_IRQ:
	case VM_DEASSERT_IRQ:
	case VM_PULSE_IRQ: {
		struct vm_irq vi;

		if (ddi_copyin(datap, &vi, sizeof (vi), md) != 0) {
			error = EFAULT;
			break;
		}
		error = vm_vgic_irq(sc->vmm_vm, vi.irq,
		    cmd == VM_ASSERT_IRQ ? VM_IRQ_ASSERT :
		    cmd == VM_DEASSERT_IRQ ? VM_IRQ_DEASSERT : VM_IRQ_PULSE);
		break;
	}
	case VM_RAISE_MSI: {
		struct vm_msi vmsi;

		if (ddi_copyin(datap, &vmsi, sizeof (vmsi), md) != 0) {
			error = EFAULT;
			break;
		}
		error = vm_vgic_msi(sc->vmm_vm, vmsi.addr, vmsi.msg);
		break;
	}
	case VM_SUSPEND: {
		struct vm_suspend vmsuspend;

		if (ddi_copyin(datap, &vmsuspend, sizeof (vmsuspend),
		    md) != 0) {
			error = EFAULT;
			break;
		}
		error = vm_suspend(sc->vmm_vm, vmsuspend.how, vmsuspend.source);
		break;
	}
	case VM_DESTROY_SELF:
		/* vmm_destroy_locked() kicks out and locks the vCPUs itself. */
		mutex_enter(&vmm_mtx);
		VERIFY0(vmm_destroy_locked(sc, VDO_DEFAULT));
		mutex_exit(&vmm_mtx);
		break;
	case VM_DESTROY_PENDING:
		/* Destruction has not begun, or vmm_ioctl() would answer. */
		*rvalp = 0;
		break;
	default:
		error = ENOTTY;
		break;
	}

	switch (lock_type) {
	case LOCK_NONE:
		break;
	case LOCK_VCPU:
		vcpu_unlock_one(vcpu);
		break;
	case LOCK_READ_HOLD:
		vmm_read_unlock(sc);
		break;
	case LOCK_WRITE_HOLD:
		vmm_write_unlock(sc);
		break;
	}
	return (error);
}
