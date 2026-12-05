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
 * VMID allocation.
 *
 * Each VM holds a cookie made of a generation (above bit 16) and a VMID (the
 * low 16 bits).  A VMID is handed out at most once per generation, so stage-2
 * TLB entries tagged with it can only belong to its holder.  When the VMIDs
 * run out, the generation advances, every VMID is released except those that
 * vCPUs are running with right now, and all EL1&0 TLB entries are
 * invalidated.  A VM whose cookie is from an old generation gets its running
 * VMID back if it was kept, or a new one otherwise.
 *
 * vmid_active[] holds, per CPU, the cookie of the VM last entered there.  The
 * fast path only needs a compare-and-swap on that slot; a rollover swaps every
 * slot to zero, so an entry racing with a rollover always fails the swap and
 * takes vmid_lock.  vmid_reserved[] remembers, per CPU, the VMID kept across
 * the last rollover for a CPU that had not entered a guest since.
 *
 * Callers have all of DAIF masked, so vmid_lock is a spin lock.
 */

#include <sys/types.h>
#include <sys/cpuid.h>
#include <sys/atomic.h>
#include <sys/bitmap.h>
#include <sys/cpuvar.h>
#include <sys/debug.h>
#include <sys/errno.h>
#include <sys/kmem.h>
#include <sys/systm.h>
#include <sys/machlock.h>
#include <sys/archsystm.h>
#include <sys/hyp_caps.h>

#include "vmm_hyp.h"

#define	VMID_GEN_SHIFT	16
#define	VMID_GEN_ONE	(1UL << VMID_GEN_SHIFT)
#define	VMID_MASK	(VMID_GEN_ONE - 1)
#define	VMID_GEN(c)	((c) & ~VMID_MASK)
#define	VMID(c)		((c) & VMID_MASK)

/* Width of the VMID space in bits, 0 for the hardware width. */
uint_t vmm_vmid_bits = 0;

static lock_t vmid_lock;
static uint_t vmid_hw_bits;
static uint_t vmid_count;
static uint64_t vmid_gen;
static ulong_t *vmid_map;
static size_t vmid_map_size;
static volatile uint64_t *vmid_active;
static uint64_t *vmid_reserved;

int
vmm_vmid_init(void)
{
	vmid_hw_bits = hyp_vmid_bits();
	if (vmid_hw_bits != 8 && vmid_hw_bits != 16)
		return (ENOTSUP);

	vmid_map_size = BT_SIZEOFMAP(1UL << vmid_hw_bits);
	vmid_map = kmem_zalloc(vmid_map_size, KM_SLEEP);
	vmid_active = kmem_zalloc(NCPU * sizeof (uint64_t), KM_SLEEP);
	vmid_reserved = kmem_zalloc(NCPU * sizeof (uint64_t), KM_SLEEP);
	LOCK_INIT_CLEAR(&vmid_lock);
	vmid_gen = VMID_GEN_ONE;
	vmm_vmid_reset();
	return (0);
}

void
vmm_vmid_fini(void)
{
	kmem_free(vmid_map, vmid_map_size);
	kmem_free((void *)vmid_active, NCPU * sizeof (uint64_t));
	kmem_free(vmid_reserved, NCPU * sizeof (uint64_t));
	vmid_map = NULL;
	vmid_active = NULL;
	vmid_reserved = NULL;
}

bool
vmm_vmid_16bit(void)
{
	return (vmid_hw_bits == 16);
}

static void
vmid_flush_all(void)
{
	dsb(ish);
	tlbi_alle1is();
	tlbi_sync_ish();
	isb();
}

/*
 * Start a new generation with the width vmm_vmid_bits asks for.  Only called
 * while no VM exists, so there is nothing to keep.
 */
void
vmm_vmid_reset(void)
{
	uint_t bits = vmm_vmid_bits;
	uint64_t s;

	if (bits < 2 || bits > vmid_hw_bits)
		bits = vmid_hw_bits;

	s = disable_interrupts();
	lock_set(&vmid_lock);
	vmid_count = 1U << bits;
	vmid_gen += VMID_GEN_ONE;
	bzero(vmid_map, vmid_map_size);
	BT_SET(vmid_map, 0);
	for (uint_t i = 0; i < NCPU; i++) {
		vmid_active[i] = 0;
		vmid_reserved[i] = 0;
	}
	vmid_flush_all();
	lock_clear(&vmid_lock);
	restore_interrupts(s);
}

static void
vmid_rollover(void)
{
	vmid_gen += VMID_GEN_ONE;
	bzero(vmid_map, vmid_map_size);
	BT_SET(vmid_map, 0);

	for (uint_t i = 0; i < NCPU; i++) {
		uint64_t c = atomic_swap_64(&vmid_active[i], 0);

		if (c == 0)
			c = vmid_reserved[i];
		if (c != 0)
			BT_SET(vmid_map, VMID(c));
		vmid_reserved[i] = c;
	}
	vmid_flush_all();
}

static bool
vmid_update_reserved(uint64_t old, uint64_t new)
{
	bool hit = false;

	for (uint_t i = 0; i < NCPU; i++) {
		if (vmid_reserved[i] == old) {
			vmid_reserved[i] = new;
			hit = true;
		}
	}
	return (hit);
}

static uint64_t
vmid_find_free(void)
{
	for (uint_t v = 1; v < vmid_count; v++) {
		if (!BT_TEST(vmid_map, v))
			return (v);
	}
	return (0);
}

static int
vmid_new(volatile uint64_t *cookiep)
{
	uint64_t old = *cookiep;
	uint64_t vmid;

	if (old != 0) {
		uint64_t new = vmid_gen | VMID(old);

		if (vmid_update_reserved(old, new)) {
			*cookiep = new;
			return (0);
		}
		if (VMID(old) < vmid_count && !BT_TEST(vmid_map, VMID(old))) {
			BT_SET(vmid_map, VMID(old));
			*cookiep = new;
			return (0);
		}
	}

	vmid = vmid_find_free();
	if (vmid == 0) {
		vmid_rollover();
		vmid = vmid_find_free();
		if (vmid == 0)
			return (EAGAIN);
	}
	BT_SET(vmid_map, vmid);
	*cookiep = vmid_gen | vmid;
	return (0);
}

/*
 * Make the VM's VMID valid on this CPU and return it in *vmidp.  Called with
 * all of DAIF masked; the result stays valid until DAIF is unmasked.
 */
int
vmm_vmid_activate(volatile uint64_t *cookiep, processorid_t cpu,
    uint64_t *vmidp)
{
	uint64_t cookie = *cookiep;
	uint64_t old = vmid_active[cpu];
	int err = 0;

	if (old != 0 && cookie != 0 && VMID_GEN(cookie) == vmid_gen &&
	    atomic_cas_64(&vmid_active[cpu], old, cookie) == old) {
		*vmidp = VMID(cookie);
		return (0);
	}

	lock_set(&vmid_lock);
	if (*cookiep == 0 || VMID_GEN(*cookiep) != vmid_gen)
		err = vmid_new(cookiep);
	if (err == 0) {
		vmid_active[cpu] = *cookiep;
		*vmidp = VMID(*cookiep);
	}
	lock_clear(&vmid_lock);
	return (err);
}

/*
 * The VM is gone.  Its VMID stays allocated until the next rollover, since
 * TLB entries tagged with it may remain until then.
 */
void
vmm_vmid_release(uint64_t cookie)
{
	uint64_t s;

	if (cookie == 0)
		return;

	s = disable_interrupts();
	lock_set(&vmid_lock);
	for (uint_t i = 0; i < NCPU; i++) {
		(void) atomic_cas_64(&vmid_active[i], cookie, 0);
		if (vmid_reserved[i] == cookie)
			vmid_reserved[i] = 0;
	}
	lock_clear(&vmid_lock);
	restore_interrupts(s);
}
