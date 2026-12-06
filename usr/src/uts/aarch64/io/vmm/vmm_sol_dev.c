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
 * /dev/vmmctl and /dev/vmm/<name> for arm64 guests.  The instance life cycle,
 * zone handling, devmem offsets and VM locking follow the x86 vmm_sol_dev.c;
 * the ioctl set is the subset arm64 implements, in vmm_sol_ioctl.c, and the
 * vmm_drv interface is in vmm_drv.c.  There is no HMA registration yet.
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

static kmutex_t		vmmdev_mtx;
static dev_info_t	*vmmdev_dip;
static sdev_plugin_hdl_t vmmdev_sdev_hdl;

kmutex_t		vmm_mtx;
static list_t		vmm_list;
static id_space_t	*vmm_minors;
static void		*vmm_statep;

#define	VMM_SDEV_ROOT	"/dev/vmm"


static vmm_softc_t *
vmm_lookup(const char *name)
{
	vmm_softc_t *sc;

	ASSERT(MUTEX_HELD(&vmm_mtx));

	for (sc = list_head(&vmm_list); sc != NULL;
	    sc = list_next(&vmm_list, sc)) {
		if (strcmp(sc->vmm_name, name) == 0)
			break;
	}
	return (sc);
}

static int
vmmdev_do_vm_create(const struct vm_create_req *req, cred_t *cr)
{
	vmm_softc_t *sc = NULL;
	const char *name = req->name;
	minor_t minor;
	size_t len;
	int error = ENOMEM;

	len = strnlen(name, VM_MAX_NAMELEN);
	if (len == 0)
		return (EINVAL);
	if (len >= VM_MAX_NAMELEN)
		return (ENAMETOOLONG);
	if (strchr(name, '/') != NULL)
		return (EINVAL);

	mutex_enter(&vmm_mtx);
	if (vmm_lookup(name) != NULL) {
		mutex_exit(&vmm_mtx);
		return (EEXIST);
	}

	/* Allow only one instance per non-global zone. */
	if (!INGLOBALZONE(curproc)) {
		for (sc = list_head(&vmm_list); sc != NULL;
		    sc = list_next(&vmm_list, sc)) {
			if (sc->vmm_zone == curzone) {
				mutex_exit(&vmm_mtx);
				return (EINVAL);
			}
		}
		sc = NULL;
	}

	minor = id_alloc(vmm_minors);
	if (ddi_soft_state_zalloc(vmm_statep, minor) != DDI_SUCCESS)
		goto fail;
	if ((sc = ddi_get_soft_state(vmm_statep, minor)) == NULL) {
		ddi_soft_state_free(vmm_statep, minor);
		goto fail;
	}
	if (ddi_create_minor_node(vmmdev_dip, name, S_IFCHR, minor,
	    DDI_PSEUDO, 0) != DDI_SUCCESS)
		goto fail_soft;

	error = vm_create(req->flags, &sc->vmm_vm);
	if (error != 0) {
		ddi_remove_minor_node(vmmdev_dip, name);
		goto fail_soft;
	}

	(void) strlcpy(sc->vmm_name, name, sizeof (sc->vmm_name));
	sc->vmm_minor = minor;
	list_create(&sc->vmm_devmem_list, sizeof (vmm_devmem_entry_t),
	    offsetof(vmm_devmem_entry_t, vde_node));
	cv_init(&sc->vmm_cv, NULL, CV_DEFAULT, NULL);
	rw_init(&sc->vmm_rwlock, NULL, RW_DEFAULT, NULL);
	vmm_drv_sc_init(sc);
	sc->vmm_zone = crgetzone(cr);
	zone_hold(sc->vmm_zone);
	(void) vmm_zsd_add_vm(sc);

	list_insert_tail(&vmm_list, sc);
	mutex_exit(&vmm_mtx);
	return (0);

fail_soft:
	ddi_soft_state_free(vmm_statep, minor);
fail:
	id_free(vmm_minors, minor);
	mutex_exit(&vmm_mtx);
	return (error);
}

static void
vmm_destroy_begin(vmm_softc_t *sc, vmm_destroy_opts_t opts)
{
	ASSERT(MUTEX_HELD(&vmm_mtx));
	ASSERT0(sc->vmm_flags & VMM_DESTROY);

	sc->vmm_flags |= VMM_DESTROY;

	/*
	 * Lock and unlock every vCPU to kick it out of guest context; it
	 * cannot return now that the instance is marked for destruction.
	 */
	const int maxcpus = vm_get_maxcpus(sc->vmm_vm);
	for (int vcpuid = 0; vcpuid < maxcpus; vcpuid++) {
		struct vcpu *vcpu = vm_vcpu(sc->vmm_vm, vcpuid);

		if (vcpu == NULL)
			continue;
		vcpu_lock_one(vcpu);
		vcpu_unlock_one(vcpu);
	}

	vmmdev_devmem_purge(sc);
	if ((opts & VDO_NO_CLEAN_ZSD) == 0)
		vmm_zsd_rem_vm(sc);
	zone_rele(sc->vmm_zone);

	vmm_drv_purge(sc);
}

static bool
vmm_destroy_ready(vmm_softc_t *sc)
{
	ASSERT(MUTEX_HELD(&vmm_mtx));
	return ((sc->vmm_flags & (VMM_HELD | VMM_IS_OPEN)) == 0);
}

static void
vmm_destroy_finish(vmm_softc_t *sc)
{
	const minor_t minor = sc->vmm_minor;

	ASSERT(MUTEX_HELD(&vmm_mtx));
	ASSERT(vmm_destroy_ready(sc));

	list_remove(&vmm_list, sc);
	vm_destroy(sc->vmm_vm);
	ddi_remove_minor_node(vmmdev_dip, sc->vmm_name);
	(void) devfs_clean(ddi_get_parent(vmmdev_dip), NULL, DV_CLEAN_FORCE);
	list_destroy(&sc->vmm_devmem_list);
	vmm_drv_sc_fini(sc);
	cv_destroy(&sc->vmm_cv);
	rw_destroy(&sc->vmm_rwlock);
	ddi_soft_state_free(vmm_statep, minor);
	id_free(vmm_minors, minor);
}

/*
 * Begin, or try to finish, destruction of an instance.  It finishes once the
 * instance device is no longer open.
 */
int
vmm_destroy_locked(vmm_softc_t *sc, vmm_destroy_opts_t opts)
{
	ASSERT(MUTEX_HELD(&vmm_mtx));

	if ((sc->vmm_flags & VMM_DESTROY) == 0)
		vmm_destroy_begin(sc, opts);

	if (vmm_destroy_ready(sc)) {
		if (sc->vmm_destroy_waiters != 0) {
			cv_broadcast(&sc->vmm_cv);
			while (sc->vmm_destroy_waiters != 0)
				cv_wait(&sc->vmm_cv, &vmm_mtx);
		}
		vmm_destroy_finish(sc);
		return (0);
	}

	if ((opts & VDO_ATTEMPT_WAIT) != 0) {
		int err = 0;

		sc->vmm_destroy_waiters++;
		while (!vmm_destroy_ready(sc) && err == 0) {
			if (cv_wait_sig(&sc->vmm_cv, &vmm_mtx) <= 0)
				err = EINTR;
		}
		sc->vmm_destroy_waiters--;
		/* The destroying thread may be waiting for the last waiter. */
		if (sc->vmm_destroy_waiters == 0)
			cv_signal(&sc->vmm_cv);
		return (err);
	}
	return (0);
}

void
vmm_zone_vm_destroy(vmm_softc_t *sc)
{
	mutex_enter(&vmm_mtx);
	VERIFY0(vmm_destroy_locked(sc, VDO_NO_CLEAN_ZSD));
	mutex_exit(&vmm_mtx);
}

static int
vmmdev_do_vm_destroy(const struct vm_destroy_req *req, cred_t *cr)
{
	vmm_softc_t *sc;
	int err;

	if (crgetuid(cr) != 0)
		return (EPERM);

	mutex_enter(&vmm_mtx);
	sc = vmm_lookup(req->name);
	if (sc == NULL) {
		mutex_exit(&vmm_mtx);
		return (ENOENT);
	}
	if (!INGLOBALZONE(curproc) && sc->vmm_zone != curzone) {
		mutex_exit(&vmm_mtx);
		return (EPERM);
	}
	err = vmm_destroy_locked(sc, VDO_ATTEMPT_WAIT);
	mutex_exit(&vmm_mtx);
	return (err);
}

static int
vmm_open(dev_t *devp, int flag, int otyp, cred_t *credp __unused)
{
	vmm_softc_t *sc;
	minor_t minor;

	if (curproc->p_model != DATAMODEL_LP64)
		return (EFBIG);

	minor = getminor(*devp);
	if (minor == VMM_CTL_MINOR) {
		/* The control device must be opened exclusively. */
		if ((flag & FEXCL) != FEXCL || otyp != OTYP_CHR)
			return (EINVAL);
		return (0);
	}

	mutex_enter(&vmm_mtx);
	sc = ddi_get_soft_state(vmm_statep, minor);
	if (sc == NULL || (sc->vmm_flags & VMM_DESTROY) != 0) {
		mutex_exit(&vmm_mtx);
		return (ENXIO);
	}
	sc->vmm_flags |= VMM_IS_OPEN;
	mutex_exit(&vmm_mtx);
	return (0);
}

static int
vmm_close(dev_t dev, int flag __unused, int otyp __unused,
    cred_t *credp __unused)
{
	const minor_t minor = getminor(dev);
	vmm_softc_t *sc;

	if (minor == VMM_CTL_MINOR)
		return (0);

	mutex_enter(&vmm_mtx);
	sc = ddi_get_soft_state(vmm_statep, minor);
	if (sc == NULL) {
		mutex_exit(&vmm_mtx);
		return (ENXIO);
	}

	VERIFY3U(sc->vmm_flags & VMM_IS_OPEN, !=, 0);
	sc->vmm_flags &= ~VMM_IS_OPEN;
	if ((sc->vmm_flags & VMM_DESTROY) != 0)
		VERIFY0(vmm_destroy_locked(sc, VDO_DEFAULT));
	mutex_exit(&vmm_mtx);
	return (0);
}

static int
vmm_ctl_ioctl(int cmd, intptr_t arg, int md, cred_t *cr, int *rvalp)
{
	void *argp = (void *)arg;

	switch (cmd) {
	case VMM_CREATE_VM: {
		struct vm_create_req req;

		if ((md & FWRITE) == 0)
			return (EPERM);
		if (ddi_copyin(argp, &req, sizeof (req), md) != 0)
			return (EFAULT);
		req.name[sizeof (req.name) - 1] = '\0';
		return (vmmdev_do_vm_create(&req, cr));
	}
	case VMM_DESTROY_VM: {
		struct vm_destroy_req req;

		if ((md & FWRITE) == 0)
			return (EPERM);
		if (ddi_copyin(argp, &req, sizeof (req), md) != 0)
			return (EFAULT);
		req.name[sizeof (req.name) - 1] = '\0';
		return (vmmdev_do_vm_destroy(&req, cr));
	}
	case VMM_VM_SUPPORTED:
		return (0);
	case VMM_RESV_QUERY:
	case VMM_RESV_SET_TARGET:
		return (vmmr_ioctl(cmd, arg, md, cr, rvalp));
	default:
		return (ENOTTY);
	}
}

static int
vmm_ioctl(dev_t dev, int cmd, intptr_t arg, int mode, cred_t *credp,
    int *rvalp)
{
	vmm_softc_t *sc;
	minor_t minor;

	if (curproc->p_model != DATAMODEL_LP64)
		return (EFBIG);
	if (ddi_model_convert_from(mode & FMODELS) != DDI_MODEL_NONE)
		return (ENOTSUP);

	if (cmd == VMM_INTERFACE_VERSION) {
		*rvalp = VMM_CURRENT_INTERFACE_VERSION;
		return (0);
	}

	minor = getminor(dev);
	if (minor == VMM_CTL_MINOR)
		return (vmm_ctl_ioctl(cmd, arg, mode, credp, rvalp));

	sc = ddi_get_soft_state(vmm_statep, minor);
	VERIFY(sc != NULL);

	/* Turn away an instance being destroyed, except to say so. */
	if ((sc->vmm_flags & VMM_DESTROY) != 0) {
		if (cmd == VM_DESTROY_PENDING) {
			*rvalp = 1;
			return (0);
		}
		return (ENXIO);
	}
	return (vmmdev_do_ioctl(sc, cmd, arg, mode, rvalp));
}

static int
vmm_segmap(dev_t dev, off_t off, struct as *as, caddr_t *addrp, off_t len,
    unsigned int prot, unsigned int maxprot, unsigned int flags,
    cred_t *credp __unused)
{
	const minor_t minor = getminor(dev);
	vmm_softc_t *sc;
	int err;

	if (minor == VMM_CTL_MINOR)
		return (ENODEV);
	if (off < 0 || len <= 0 || sum_overflows_off(off, len))
		return (EINVAL);
	if ((prot & PROT_USER) == 0)
		return (EACCES);

	sc = ddi_get_soft_state(vmm_statep, minor);
	VERIFY(sc != NULL);
	if ((sc->vmm_flags & VMM_DESTROY) != 0)
		return (ENXIO);

	/* The read lock keeps the memory map stable. */
	vmm_read_lock(sc);
	if (off >= VM_DEVMEM_START) {
		int segid;
		off_t segoff;

		if (!vmmdev_devmem_segid(sc, off, len, &segid, &segoff)) {
			err = ENODEV;
		} else {
			err = vm_segmap_obj(sc->vmm_vm, segid, segoff, len, as,
			    addrp, prot, maxprot, flags);
		}
	} else {
		err = vm_segmap_space(sc->vmm_vm, off, as, addrp, len, prot,
		    maxprot, flags);
	}
	vmm_read_unlock(sc);
	return (err);
}

/* Take a hold on the instance behind fp for a vmm_drv consumer. */
int
vmm_drv_hold(file_t *fp, cred_t *cr, vmm_hold_t **holdp)
{
	vnode_t *vp = fp->f_vnode;
	vmm_softc_t *sc;
	vmm_hold_t *hold;
	int err = 0;

	if (vp->v_type != VCHR)
		return (ENXIO);
	const major_t major = getmajor(vp->v_rdev);
	const minor_t minor = getminor(vp->v_rdev);

	mutex_enter(&vmmdev_mtx);
	if (vmmdev_dip == NULL || major != ddi_driver_major(vmmdev_dip)) {
		mutex_exit(&vmmdev_mtx);
		return (ENOENT);
	}
	mutex_enter(&vmm_mtx);
	mutex_exit(&vmmdev_mtx);

	if (minor == VMM_CTL_MINOR ||
	    (sc = ddi_get_soft_state(vmm_statep, minor)) == NULL) {
		err = ENOENT;
		goto out;
	}
	if ((sc->vmm_flags & VMM_DESTROY) != 0) {
		err = EBUSY;
		goto out;
	}

	hold = kmem_zalloc(sizeof (*hold), KM_SLEEP);
	hold->vmh_sc = sc;
	hold->vmh_release_req = B_FALSE;
	list_insert_tail(&sc->vmm_holds, hold);
	sc->vmm_flags |= VMM_HELD;
	*holdp = hold;

out:
	mutex_exit(&vmm_mtx);
	return (err);
}

void
vmm_drv_rele(vmm_hold_t *hold)
{
	vmm_softc_t *sc;

	ASSERT(hold != NULL);
	ASSERT(hold->vmh_sc != NULL);
	VERIFY0(hold->vmh_mmio_hook_cnt);

	mutex_enter(&vmm_mtx);
	sc = hold->vmh_sc;
	list_remove(&sc->vmm_holds, hold);
	kmem_free(hold, sizeof (*hold));

	if (list_is_empty(&sc->vmm_holds)) {
		sc->vmm_flags &= ~VMM_HELD;
		/* A destruction already under way may finish now. */
		if ((sc->vmm_flags & VMM_DESTROY) != 0)
			VERIFY0(vmm_destroy_locked(sc, VDO_DEFAULT));
	}
	mutex_exit(&vmm_mtx);
}

static sdev_plugin_validate_t
vmm_sdev_validate(sdev_ctx_t ctx)
{
	const char *name = sdev_ctx_name(ctx);
	sdev_plugin_validate_t ret;
	vmm_softc_t *sc;
	minor_t minor;

	if (sdev_ctx_vtype(ctx) != VCHR)
		return (SDEV_VTOR_INVALID);

	VERIFY0(sdev_ctx_minor(ctx, &minor));

	mutex_enter(&vmm_mtx);
	if ((sc = vmm_lookup(name)) == NULL)
		ret = SDEV_VTOR_INVALID;
	else if (sc->vmm_minor != minor)
		ret = SDEV_VTOR_STALE;
	else
		ret = SDEV_VTOR_VALID;
	mutex_exit(&vmm_mtx);
	return (ret);
}

static int
vmm_sdev_filldir(sdev_ctx_t ctx)
{
	vmm_softc_t *sc;
	int ret = 0;

	if (strcmp(sdev_ctx_path(ctx), VMM_SDEV_ROOT) != 0)
		return (EINVAL);

	mutex_enter(&vmm_mtx);
	ASSERT(vmmdev_dip != NULL);
	for (sc = list_head(&vmm_list); sc != NULL;
	    sc = list_next(&vmm_list, sc)) {
		if (!INGLOBALZONE(curproc) && sc->vmm_zone != curzone)
			continue;
		ret = sdev_plugin_mknod(ctx, sc->vmm_name, S_IFCHR | 0600,
		    makedevice(ddi_driver_major(vmmdev_dip), sc->vmm_minor));
		if (ret != 0 && ret != EEXIST)
			break;
		ret = 0;
	}
	mutex_exit(&vmm_mtx);
	return (ret);
}

static void
vmm_sdev_inactive(sdev_ctx_t ctx __unused)
{
}

static sdev_plugin_ops_t vmm_sdev_ops = {
	.spo_version = SDEV_PLUGIN_VERSION,
	.spo_flags = SDEV_PLUGIN_SUBDIR,
	.spo_validate = vmm_sdev_validate,
	.spo_filldir = vmm_sdev_filldir,
	.spo_inactive = vmm_sdev_inactive
};

static int
vmm_info(dev_info_t *dip __unused, ddi_info_cmd_t cmd, void *arg __unused,
    void **result)
{
	switch (cmd) {
	case DDI_INFO_DEVT2DEVINFO:
		*result = (void *)vmmdev_dip;
		return (DDI_SUCCESS);
	case DDI_INFO_DEVT2INSTANCE:
		*result = (void *)0;
		return (DDI_SUCCESS);
	default:
		return (DDI_FAILURE);
	}
}

static int
vmm_attach(dev_info_t *dip, ddi_attach_cmd_t cmd)
{
	sdev_plugin_hdl_t sph;

	if (cmd != DDI_ATTACH)
		return (DDI_FAILURE);

	mutex_enter(&vmmdev_mtx);
	if (vmmdev_dip != NULL) {
		mutex_exit(&vmmdev_mtx);
		return (DDI_FAILURE);
	}

	if (vmm_mod_load() != 0) {
		mutex_exit(&vmmdev_mtx);
		return (DDI_FAILURE);
	}

	/* Instance nodes are created on demand. */
	if (ddi_create_minor_node(dip, "ctl", S_IFCHR, VMM_CTL_MINOR,
	    DDI_PSEUDO, 0) != DDI_SUCCESS)
		goto fail;

	sph = sdev_plugin_register(VMM_MODULE_NAME, &vmm_sdev_ops, NULL);
	if (sph == (sdev_plugin_hdl_t)NULL) {
		ddi_remove_minor_node(dip, NULL);
		goto fail;
	}

	ddi_report_dev(dip);
	vmmdev_sdev_hdl = sph;
	vmmdev_dip = dip;
	mutex_exit(&vmmdev_mtx);
	return (DDI_SUCCESS);

fail:
	vmm_mod_unload();
	mutex_exit(&vmmdev_mtx);
	return (DDI_FAILURE);
}

static int
vmm_detach(dev_info_t *dip, ddi_detach_cmd_t cmd)
{
	if (cmd != DDI_DETACH)
		return (DDI_FAILURE);

	mutex_enter(&vmmdev_mtx);
	mutex_enter(&vmm_mtx);
	if (!list_is_empty(&vmm_list)) {
		mutex_exit(&vmm_mtx);
		mutex_exit(&vmmdev_mtx);
		return (DDI_FAILURE);
	}
	mutex_exit(&vmm_mtx);

	if (!vmmr_is_empty()) {
		mutex_exit(&vmmdev_mtx);
		return (DDI_FAILURE);
	}

	VERIFY(vmmdev_sdev_hdl != (sdev_plugin_hdl_t)NULL);
	if (sdev_plugin_unregister(vmmdev_sdev_hdl) != 0) {
		mutex_exit(&vmmdev_mtx);
		return (DDI_FAILURE);
	}
	vmmdev_sdev_hdl = (sdev_plugin_hdl_t)NULL;

	ddi_remove_minor_node(dip, "ctl");
	vmmdev_dip = NULL;
	vmm_mod_unload();
	mutex_exit(&vmmdev_mtx);
	return (DDI_SUCCESS);
}

static struct cb_ops vmm_cb_ops = {
	vmm_open,
	vmm_close,
	nodev,		/* strategy */
	nodev,		/* print */
	nodev,		/* dump */
	nodev,		/* read */
	nodev,		/* write */
	vmm_ioctl,
	nodev,		/* devmap */
	nodev,		/* mmap */
	vmm_segmap,
	nochpoll,	/* poll */
	ddi_prop_op,
	NULL,
	D_NEW | D_MP | D_DEVMAP
};

static struct dev_ops vmm_ops = {
	DEVO_REV,
	0,
	vmm_info,
	nulldev,	/* identify */
	nulldev,	/* probe */
	vmm_attach,
	vmm_detach,
	nodev,		/* reset */
	&vmm_cb_ops,
	(struct bus_ops *)NULL
};

static struct modldrv modldrv = {
	&mod_driverops,
	"bhyve vmm",
	&vmm_ops
};

static struct modlinkage modlinkage = {
	MODREV_1,
	&modldrv,
	NULL
};

int
_init(void)
{
	int error;

	mutex_init(&vmmdev_mtx, NULL, MUTEX_DRIVER, NULL);
	mutex_init(&vmm_mtx, NULL, MUTEX_DRIVER, NULL);
	list_create(&vmm_list, sizeof (vmm_softc_t),
	    offsetof(vmm_softc_t, vmm_node));
	vmm_minors = id_space_create("vmm_minors", VMM_CTL_MINOR + 1,
	    MAXMIN32);

	error = ddi_soft_state_init(&vmm_statep, sizeof (vmm_softc_t), 0);
	if (error != 0)
		goto fail_soft;

	error = vmmr_init();
	if (error != 0) {
		ddi_soft_state_fini(&vmm_statep);
		goto fail_soft;
	}

	vmm_zsd_init();

	error = mod_install(&modlinkage);
	if (error != 0) {
		vmm_zsd_fini();
		vmmr_fini();
		ddi_soft_state_fini(&vmm_statep);
		goto fail_soft;
	}
	return (0);

fail_soft:
	id_space_destroy(vmm_minors);
	list_destroy(&vmm_list);
	mutex_destroy(&vmm_mtx);
	mutex_destroy(&vmmdev_mtx);
	return (error);
}

int
_fini(void)
{
	int error;

	error = mod_remove(&modlinkage);
	if (error != 0)
		return (error);

	vmm_zsd_fini();
	vmmr_fini();
	ddi_soft_state_fini(&vmm_statep);
	id_space_destroy(vmm_minors);
	list_destroy(&vmm_list);
	mutex_destroy(&vmm_mtx);
	mutex_destroy(&vmmdev_mtx);
	return (0);
}

int
_info(struct modinfo *modinfop)
{
	return (mod_info(&modlinkage, modinfop));
}
