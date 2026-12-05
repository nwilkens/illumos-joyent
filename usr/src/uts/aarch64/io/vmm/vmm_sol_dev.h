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

#ifndef _VMM_SOL_DEV_H
#define	_VMM_SOL_DEV_H

/* Shared by vmm_sol_dev.c and vmm_sol_ioctl.c. */

#include <sys/types.h>
#include <sys/ksynch.h>
#include <sys/vmm_impl.h>

#ifdef __cplusplus
extern "C" {
#endif

struct vcpu;

typedef enum vmm_destroy_opts {
	VDO_DEFAULT		= 0,
	/* The zone is going away and its ZSD is already being cleaned up. */
	VDO_NO_CLEAN_ZSD	= (1 << 0),
	/* Wait for destruction to complete. */
	VDO_ATTEMPT_WAIT	= (1 << 1),
} vmm_destroy_opts_t;

extern int vmm_destroy_locked(vmm_softc_t *, vmm_destroy_opts_t);

/* Protects vmm_list and instance life cycle. */
extern kmutex_t vmm_mtx;

extern int vmmdev_do_ioctl(vmm_softc_t *, int, intptr_t, int, int *);
extern bool vmmdev_devmem_segid(vmm_softc_t *, off_t, off_t, int *, off_t *);
extern void vmmdev_devmem_purge(vmm_softc_t *);
extern void vcpu_lock_one(struct vcpu *);
extern void vcpu_unlock_one(struct vcpu *);
extern void vmm_read_lock(vmm_softc_t *);
extern void vmm_read_unlock(vmm_softc_t *);

#ifdef __cplusplus
}
#endif

#endif /* _VMM_SOL_DEV_H */
