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
 * Guest memory of an arm64 VM: memory segments (vm_objects) and their
 * mappings into the guest physical space, and the MMIO ranges in-kernel
 * drivers emulate.  Callers serialize changes with the VM write lock, which
 * also freezes every vCPU, so a vCPU in vm_run() sees a stable map.
 */

#include <sys/types.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kmem.h>
#include <sys/cpuvar.h>
#include <sys/mman.h>
#include <sys/errno.h>

#include <sys/vmm.h>
#include <sys/vmm_dev.h>
#include <sys/vmm_kernel.h>
#include <sys/vmm_vm.h>

struct mem_seg {
	size_t		len;
	bool		sysmem;
	vm_object_t	*object;
};
#define	VM_MAX_MEMSEGS	5

struct mem_map {
	uint64_t	gpa;
	size_t		len;
	uintptr_t	segoff;
	int		segid;
	int		prot;
	int		flags;
};
#define	VM_MAX_MEMMAPS	8

struct mmio_hook {
	mmio_handler_t	mh_func;
	void		*mh_arg;
	uint64_t	mh_addr;
	uint32_t	mh_size;
};
#define	VM_MAX_MMIOHOOKS	32

struct vm_mem {
	struct mem_map	mem_maps[VM_MAX_MEMMAPS];
	struct mem_seg	mem_segs[VM_MAX_MEMSEGS];
	struct mmio_hook mem_hooks[VM_MAX_MMIOHOOKS];
	struct vmspace	*vmspace;
	bool		transient;
};

static void vm_free_memmap(struct vm_mem *, int);

struct vm_mem *
vm_mem_alloc(struct vmspace *vmspace, bool transient)
{
	struct vm_mem *mem;

	mem = kmem_zalloc(sizeof (*mem), KM_SLEEP);
	mem->vmspace = vmspace;
	mem->transient = transient;
	return (mem);
}

/* Unmap and release everything; the vmspace itself stays. */
void
vm_mem_free(struct vm_mem *mem)
{
	for (uint_t i = 0; i < VM_MAX_MEMMAPS; i++)
		vm_free_memmap(mem, i);
	for (uint_t i = 0; i < VM_MAX_MEMSEGS; i++) {
		struct mem_seg *seg = &mem->mem_segs[i];

		if (seg->object != NULL)
			vm_object_release(seg->object);
	}
	kmem_free(mem, sizeof (*mem));
}

/*
 * Return true if 'gpa' is backed by a memory segment mapped into the guest.
 */
bool
vm_mem_allocated(struct vcpu *vcpu, uint64_t gpa)
{
	const struct vm_mem *mem = vm_get_mem(vcpu_vm(vcpu));

	for (uint_t i = 0; i < VM_MAX_MEMMAPS; i++) {
		const struct mem_map *mm = &mem->mem_maps[i];

		if (mm->len != 0 && gpa >= mm->gpa && gpa < mm->gpa + mm->len)
			return (true);
	}
	return (false);
}

int
vm_alloc_memseg(struct vm *vm, int ident, size_t len, bool sysmem)
{
	struct vm_mem *mem = vm_get_mem(vm);
	struct mem_seg *seg;
	vm_object_t *obj;

	if (ident < 0 || ident >= VM_MAX_MEMSEGS)
		return (EINVAL);
	if (len == 0 || (len & PAGEOFFSET) != 0)
		return (EINVAL);

	seg = &mem->mem_segs[ident];
	if (seg->object != NULL) {
		if (seg->len == len && seg->sysmem == sysmem)
			return (EEXIST);
		return (EINVAL);
	}

	obj = vm_object_mem_allocate(len, mem->transient);
	if (obj == NULL)
		return (ENOMEM);

	seg->len = len;
	seg->object = obj;
	seg->sysmem = sysmem;
	return (0);
}

int
vm_get_memseg(struct vm *vm, int ident, size_t *len, bool *sysmem,
    vm_object_t **objptr)
{
	struct vm_mem *mem = vm_get_mem(vm);
	struct mem_seg *seg;

	if (ident < 0 || ident >= VM_MAX_MEMSEGS)
		return (EINVAL);

	seg = &mem->mem_segs[ident];
	if (len != NULL)
		*len = seg->len;
	if (sysmem != NULL)
		*sysmem = seg->sysmem;
	if (objptr != NULL)
		*objptr = seg->object;
	return (0);
}

void
vm_free_memseg(struct vm *vm, int ident)
{
	struct vm_mem *mem = vm_get_mem(vm);
	struct mem_seg *seg;

	VERIFY(ident >= 0 && ident < VM_MAX_MEMSEGS);

	seg = &mem->mem_segs[ident];
	if (seg->object != NULL) {
		vm_object_release(seg->object);
		bzero(seg, sizeof (*seg));
	}
}

int
vm_mmap_memseg(struct vm *vm, uint64_t gpa, int segid, uintptr_t off,
    size_t len, int prot, int flags)
{
	struct vm_mem *mem = vm_get_mem(vm);
	struct mem_map *map = NULL;
	const struct mem_seg *seg;
	const uintptr_t end = off + len;
	int error;

	if (prot == 0 || (prot & ~(PROT_ALL)) != 0)
		return (EINVAL);
	if ((flags & ~VM_MEMMAP_F_WIRED) != 0)
		return (EINVAL);
	if (segid < 0 || segid >= VM_MAX_MEMSEGS)
		return (EINVAL);
	seg = &mem->mem_segs[segid];
	if (seg->object == NULL)
		return (EINVAL);
	if (((gpa | off | end) & PAGEOFFSET) != 0)
		return (EINVAL);
	if (end <= off || end > seg->len)
		return (EINVAL);
	if (gpa >= VMM_IPA_SIZE || len > VMM_IPA_SIZE - gpa)
		return (EINVAL);

	for (uint_t i = 0; i < VM_MAX_MEMMAPS; i++) {
		if (mem->mem_maps[i].len == 0) {
			map = &mem->mem_maps[i];
			break;
		}
	}
	if (map == NULL)
		return (ENOSPC);

	error = vmspace_map(mem->vmspace, seg->object, off, gpa, len, prot);
	if (error != 0)
		return (EFAULT);
	vm_object_reference(seg->object);

	if ((flags & VM_MEMMAP_F_WIRED) != 0) {
		error = vmspace_populate(mem->vmspace, gpa, len);
		if (error != 0) {
			VERIFY0(vmspace_unmap(mem->vmspace, gpa, len));
			return (EFAULT);
		}
	}

	map->gpa = gpa;
	map->len = len;
	map->segoff = off;
	map->segid = segid;
	map->prot = prot;
	map->flags = flags;
	return (0);
}

int
vm_munmap_memseg(struct vm *vm, uint64_t gpa, size_t len)
{
	struct vm_mem *mem = vm_get_mem(vm);

	for (uint_t i = 0; i < VM_MAX_MEMMAPS; i++) {
		const struct mem_map *m = &mem->mem_maps[i];

		if (m->len != 0 && m->gpa == gpa && m->len == len) {
			vm_free_memmap(mem, i);
			return (0);
		}
	}
	return (EINVAL);
}

int
vm_mmap_getnext(struct vm *vm, uint64_t *gpa, int *segid, uintptr_t *segoff,
    size_t *len, int *prot, int *flags)
{
	struct vm_mem *mem = vm_get_mem(vm);
	const struct mem_map *mmnext = NULL;

	for (uint_t i = 0; i < VM_MAX_MEMMAPS; i++) {
		const struct mem_map *mm = &mem->mem_maps[i];

		if (mm->len == 0 || mm->gpa < *gpa)
			continue;
		if (mmnext == NULL || mm->gpa < mmnext->gpa)
			mmnext = mm;
	}
	if (mmnext == NULL)
		return (ENOENT);

	*gpa = mmnext->gpa;
	if (segid != NULL)
		*segid = mmnext->segid;
	if (segoff != NULL)
		*segoff = mmnext->segoff;
	if (len != NULL)
		*len = mmnext->len;
	if (prot != NULL)
		*prot = mmnext->prot;
	if (flags != NULL)
		*flags = mmnext->flags;
	return (0);
}

static void
vm_free_memmap(struct vm_mem *mem, int ident)
{
	struct mem_map *mm = &mem->mem_maps[ident];

	if (mm->len != 0) {
		VERIFY0(vmspace_unmap(mem->vmspace, mm->gpa, mm->len));
		bzero(mm, sizeof (*mm));
	}
}

/*
 * Hook the guest physical range [addr, addr + size) for in-kernel emulation.
 * Hooks may not overlap, so the address serves as the cookie.
 */
int
vm_mmio_hook(struct vm *vm, uint64_t addr, uint32_t size, mmio_handler_t func,
    void *arg, void **cookiep)
{
	struct vm_mem *mem = vm_get_mem(vm);
	struct mmio_hook *free = NULL;

	if (size == 0 || addr >= VMM_IPA_SIZE || size > VMM_IPA_SIZE - addr)
		return (EINVAL);

	for (uint_t i = 0; i < VM_MAX_MMIOHOOKS; i++) {
		struct mmio_hook *mh = &mem->mem_hooks[i];

		if (mh->mh_size == 0) {
			if (free == NULL)
				free = mh;
			continue;
		}
		if (addr < mh->mh_addr + mh->mh_size &&
		    mh->mh_addr < addr + size)
			return (EEXIST);
	}
	if (free == NULL)
		return (ENOSPC);

	free->mh_func = func;
	free->mh_arg = arg;
	free->mh_addr = addr;
	free->mh_size = size;
	*cookiep = (void *)(uintptr_t)addr;
	return (0);
}

int
vm_mmio_unhook(struct vm *vm, void **cookiep)
{
	struct vm_mem *mem = vm_get_mem(vm);
	const uint64_t addr = (uint64_t)(uintptr_t)*cookiep;

	for (uint_t i = 0; i < VM_MAX_MMIOHOOKS; i++) {
		struct mmio_hook *mh = &mem->mem_hooks[i];

		if (mh->mh_size != 0 && mh->mh_addr == addr) {
			bzero(mh, sizeof (*mh));
			*cookiep = NULL;
			return (0);
		}
	}
	return (ENOENT);
}

/*
 * Offer an MMIO access to the hook covering it.  Returns ESRCH if no hook
 * covers it or the hook leaves it to userspace.
 */
int
vm_mmio_hook_service(struct vm *vm, uint64_t gpa, bool write, int bytes,
    uint64_t *valp)
{
	const struct vm_mem *mem = vm_get_mem(vm);

	for (uint_t i = 0; i < VM_MAX_MMIOHOOKS; i++) {
		const struct mmio_hook *mh = &mem->mem_hooks[i];

		if (mh->mh_size != 0 && gpa >= mh->mh_addr &&
		    gpa - mh->mh_addr < mh->mh_size) {
			return (mh->mh_func(mh->mh_arg, write, gpa, bytes,
			    valp));
		}
	}
	return (ESRCH);
}
