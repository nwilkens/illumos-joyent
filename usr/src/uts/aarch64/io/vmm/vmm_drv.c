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
 * Copyright 2019 Joyent, Inc.
 * Copyright 2026 Oxide Computer Company
 * Copyright 2026 Edgecast Cloud LLC.
 */

/*
 * The vmm_drv interface for arm64 guests: leases on guest memory, page holds,
 * MSI injection and MMIO hooks for in-kernel device emulation (viona).  It
 * follows the x86 vmm_sol_dev.c; holds are taken and released in
 * vmm_sol_dev.c, which owns the instance life cycle.
 *
 * A lease is a read hold on the VM (vmm_rwlock) that the VM write lock can
 * revoke: vmm_lease_block() marks every lease expired, calls its expiry
 * callback and waits for the lessee to break it.  Lock order: vmm_mtx, then
 * the vCPU locks, then vmm_lease_lock, then vmm_rwlock.  vmm_lease_lock is
 * dropped across expiry callbacks.
 */

#include <sys/types.h>
#include <sys/errno.h>
#include <sys/kmem.h>
#include <sys/cpuvar.h>
#include <sys/list.h>
#include <sys/sysmacros.h>
#include <sys/ddi.h>
#include <sys/sunddi.h>

#include <sys/vmm.h>
#include <sys/vmm_kernel.h>
#include <sys/vmm_impl.h>
#include <sys/vmm_vm.h>
#include <sys/vmm_drv.h>

#include "vmm_sol_dev.h"

struct vmm_lease {
	list_node_t		vml_node;
	struct vm		*vml_vm;
	vm_client_t		*vml_vmclient;
	boolean_t		vml_expired;
	boolean_t		vml_break_deferred;
	boolean_t		(*vml_expire_func)(void *);
	void			*vml_expire_arg;
	struct vmm_hold		*vml_hold;
};

void
vmm_drv_sc_init(vmm_softc_t *sc)
{
	list_create(&sc->vmm_holds, sizeof (vmm_hold_t),
	    offsetof(vmm_hold_t, vmh_node));
	mutex_init(&sc->vmm_lease_lock, NULL, MUTEX_DEFAULT, NULL);
	list_create(&sc->vmm_lease_list, sizeof (vmm_lease_t),
	    offsetof(vmm_lease_t, vml_node));
	cv_init(&sc->vmm_lease_cv, NULL, CV_DEFAULT, NULL);
}

void
vmm_drv_sc_fini(vmm_softc_t *sc)
{
	VERIFY(list_is_empty(&sc->vmm_holds));
	VERIFY(list_is_empty(&sc->vmm_lease_list));
	list_destroy(&sc->vmm_holds);
	list_destroy(&sc->vmm_lease_list);
	cv_destroy(&sc->vmm_lease_cv);
	mutex_destroy(&sc->vmm_lease_lock);
}

boolean_t
vmm_drv_release_reqd(vmm_hold_t *hold)
{
	ASSERT(hold != NULL);

	return (hold->vmh_release_req);
}

vmm_lease_t *
vmm_drv_lease_sign(vmm_hold_t *hold, boolean_t (*expiref)(void *), void *arg)
{
	vmm_softc_t *sc = hold->vmh_sc;
	vmm_lease_t *lease;

	ASSERT3P(expiref, !=, NULL);

	if (hold->vmh_release_req)
		return (NULL);

	lease = kmem_alloc(sizeof (*lease), KM_SLEEP);
	list_link_init(&lease->vml_node);
	lease->vml_expire_func = expiref;
	lease->vml_expire_arg = arg;
	lease->vml_expired = B_FALSE;
	lease->vml_break_deferred = B_FALSE;
	lease->vml_hold = hold;
	lease->vml_vm = sc->vmm_vm;
	lease->vml_vmclient = vmspace_client_alloc(vm_get_vmspace(sc->vmm_vm));

	mutex_enter(&sc->vmm_lease_lock);
	while (sc->vmm_lease_blocker != 0)
		cv_wait(&sc->vmm_lease_cv, &sc->vmm_lease_lock);
	/* A purge may have requested release while this thread waited. */
	if (hold->vmh_release_req) {
		mutex_exit(&sc->vmm_lease_lock);
		vmc_destroy(lease->vml_vmclient);
		kmem_free(lease, sizeof (*lease));
		return (NULL);
	}
	list_insert_tail(&sc->vmm_lease_list, lease);
	vmm_read_lock(sc);
	mutex_exit(&sc->vmm_lease_lock);

	return (lease);
}

static void
vmm_lease_break_locked(vmm_softc_t *sc, vmm_lease_t *lease)
{
	ASSERT(MUTEX_HELD(&sc->vmm_lease_lock));

	list_remove(&sc->vmm_lease_list, lease);
	vmm_read_unlock(sc);
	vmc_destroy(lease->vml_vmclient);
	kmem_free(lease, sizeof (*lease));
}

/*
 * Expire every lease and wait until all are broken.  A lease broken from its
 * expiry callback is released here, on another thread than the one that
 * signed it; the reader side of vmm_rwlock tolerates that.
 */
void
vmm_lease_block(vmm_softc_t *sc)
{
	list_t *list = &sc->vmm_lease_list;

	mutex_enter(&sc->vmm_lease_lock);
	VERIFY3U(sc->vmm_lease_blocker, !=, UINT_MAX);
	sc->vmm_lease_blocker++;
	if (sc->vmm_lease_blocker != 1) {
		while (!list_is_empty(list))
			cv_wait(&sc->vmm_lease_cv, &sc->vmm_lease_lock);
		mutex_exit(&sc->vmm_lease_lock);
		return;
	}

	for (vmm_lease_t *lease = list_head(list); lease != NULL; ) {
		void *arg = lease->vml_expire_arg;
		boolean_t (*expiref)(void *) = lease->vml_expire_func;
		boolean_t sync_break;

		/* Only this thread changes the list while the block is held. */
		lease->vml_expired = B_TRUE;
		mutex_exit(&sc->vmm_lease_lock);
		sync_break = expiref(arg);
		mutex_enter(&sc->vmm_lease_lock);

		vmm_lease_t *next = list_next(list, lease);
		if (sync_break)
			vmm_lease_break_locked(sc, lease);
		lease = next;
	}

	while (!list_is_empty(list)) {
		vmm_lease_t *lease = list_head(list);

		while (lease != NULL) {
			vmm_lease_t *next = list_next(list, lease);

			if (lease->vml_break_deferred)
				vmm_lease_break_locked(sc, lease);
			lease = next;
		}
		if (list_is_empty(list))
			break;
		cv_wait(&sc->vmm_lease_cv, &sc->vmm_lease_lock);
	}
	cv_broadcast(&sc->vmm_lease_cv);
	mutex_exit(&sc->vmm_lease_lock);
}

void
vmm_lease_unblock(vmm_softc_t *sc)
{
	mutex_enter(&sc->vmm_lease_lock);
	VERIFY3U(sc->vmm_lease_blocker, !=, 0);
	sc->vmm_lease_blocker--;
	if (sc->vmm_lease_blocker == 0)
		cv_broadcast(&sc->vmm_lease_cv);
	mutex_exit(&sc->vmm_lease_lock);
}

void
vmm_drv_lease_break(vmm_hold_t *hold, vmm_lease_t *lease)
{
	vmm_softc_t *sc = hold->vmh_sc;

	VERIFY3P(hold, ==, lease->vml_hold);
	VERIFY(!lease->vml_break_deferred);

	mutex_enter(&sc->vmm_lease_lock);
	if (sc->vmm_lease_blocker == 0) {
		vmm_lease_break_locked(sc, lease);
	} else {
		/* The thread in vmm_lease_block() releases it. */
		lease->vml_break_deferred = B_TRUE;
		cv_broadcast(&sc->vmm_lease_cv);
	}
	mutex_exit(&sc->vmm_lease_lock);
}

boolean_t
vmm_drv_lease_expired(vmm_lease_t *lease)
{
	return (lease->vml_expired);
}

vmm_page_t *
vmm_drv_page_hold(vmm_lease_t *lease, uintptr_t gpa, int prot)
{
	ASSERT(lease != NULL);
	ASSERT0(gpa & PAGEOFFSET);

	return ((vmm_page_t *)vmc_hold(lease->vml_vmclient, gpa, prot));
}

CTASSERT(VMPF_DEFER_DIRTY == VPF_DEFER_DIRTY);

vmm_page_t *
vmm_drv_page_hold_ext(vmm_lease_t *lease, uintptr_t gpa, int prot, int flags)
{
	ASSERT(lease != NULL);
	ASSERT0(gpa & PAGEOFFSET);

	return ((vmm_page_t *)vmc_hold_ext(lease->vml_vmclient, gpa, prot,
	    flags));
}

void
vmm_drv_page_release(vmm_page_t *vmmp)
{
	(void) vmp_release((vm_page_t *)vmmp);
}

void
vmm_drv_page_release_chain(vmm_page_t *vmmp)
{
	(void) vmp_release_chain((vm_page_t *)vmmp);
}

const void *
vmm_drv_page_readable(const vmm_page_t *vmmp)
{
	return (vmp_get_readable((const vm_page_t *)vmmp));
}

void *
vmm_drv_page_writable(const vmm_page_t *vmmp)
{
	return (vmp_get_writable((const vm_page_t *)vmmp));
}

void
vmm_drv_page_mark_dirty(vmm_page_t *vmmp)
{
	vmp_mark_dirty((vm_page_t *)vmmp);
}

void
vmm_drv_page_chain(vmm_page_t *vmmp, vmm_page_t *to_chain)
{
	vmp_chain((vm_page_t *)vmmp, (vm_page_t *)to_chain);
}

vmm_page_t *
vmm_drv_page_next(const vmm_page_t *vmmp)
{
	return ((vmm_page_t *)vmp_next((vm_page_t *)vmmp));
}

int
vmm_drv_msi(vmm_lease_t *lease, uint64_t addr, uint64_t msg)
{
	ASSERT(lease != NULL);

	return (vm_vgic_msi(lease->vml_vm, addr, msg));
}

/* arm64 has no I/O port space; I/O BARs are MMIO. */
int
vmm_drv_ioport_hook(vmm_hold_t *hold __unused, uint16_t ioport __unused,
    vmm_drv_iop_cb_t func __unused, void *arg __unused, void **cookie __unused)
{
	return (ENOTSUP);
}

void
vmm_drv_ioport_unhook(vmm_hold_t *hold __unused, void **cookie __unused)
{
	ASSERT(0);
}

int
vmm_drv_mmio_hook(vmm_hold_t *hold, uint64_t address, uint32_t size,
    vmm_drv_mmio_cb_t func, void *arg, void **cookie)
{
	vmm_softc_t *sc;
	int err;

	ASSERT(hold != NULL);
	ASSERT(cookie != NULL);

	if (UINT64_MAX - size < address)
		return (EOVERFLOW);

	sc = hold->vmh_sc;
	mutex_enter(&vmm_mtx);
	if (hold->vmh_mmio_hook_cnt == UINT_MAX) {
		mutex_exit(&vmm_mtx);
		return (ENOSPC);
	}
	hold->vmh_mmio_hook_cnt++;
	mutex_exit(&vmm_mtx);

	vmm_write_lock(sc);
	err = vm_mmio_hook(sc->vmm_vm, address, size, (mmio_handler_t)func,
	    arg, cookie);
	vmm_write_unlock(sc);

	if (err != 0) {
		mutex_enter(&vmm_mtx);
		hold->vmh_mmio_hook_cnt--;
		mutex_exit(&vmm_mtx);
	}
	return (err);
}

int
vmm_drv_mmio_unhook(vmm_hold_t *hold, void **cookie)
{
	vmm_softc_t *sc;
	int ret;

	ASSERT(hold != NULL);
	ASSERT(cookie != NULL);
	ASSERT(hold->vmh_mmio_hook_cnt != 0);

	sc = hold->vmh_sc;
	vmm_write_lock(sc);
	ret = vm_mmio_unhook(sc->vmm_vm, cookie);
	vmm_write_unlock(sc);

	if (ret == 0) {
		mutex_enter(&vmm_mtx);
		hold->vmh_mmio_hook_cnt--;
		mutex_exit(&vmm_mtx);
	}
	return (ret);
}

/*
 * Ask every holder to release the instance and break all leases.  Called
 * with vmm_mtx held, which is dropped while the leases are broken.
 */
void
vmm_drv_purge(vmm_softc_t *sc)
{
	ASSERT(MUTEX_HELD(&vmm_mtx));

	if ((sc->vmm_flags & VMM_HELD) == 0)
		return;

	for (vmm_hold_t *hold = list_head(&sc->vmm_holds); hold != NULL;
	    hold = list_next(&sc->vmm_holds, hold)) {
		hold->vmh_release_req = B_TRUE;
	}

	mutex_exit(&vmm_mtx);
	vmm_lease_block(sc);
	vmm_lease_unblock(sc);
	mutex_enter(&vmm_mtx);
}
