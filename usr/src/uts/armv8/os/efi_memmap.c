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
 * A copy of the EFI memory map, kept after the boot loader's copy is released,
 * so that firmware ranges outside phys_install (ACPI tables in reserved or NVS
 * memory, SMBIOS, PCC shared memory) can be mapped with the cache attributes
 * the firmware gives them.
 */

#include <sys/types.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kmem.h>
#include <sys/bootconf.h>
#include <sys/efi.h>
#include <sys/machsystm.h>
#include <sys/memlist.h>
#include <vm/hat.h>
#include <vm/hat_aarch64.h>

#define	EFI_PAGE_SHIFT	12

typedef struct efi_mem_range {
	uint64_t	emr_start;
	uint64_t	emr_end;
	uint32_t	emr_type;
	uint64_t	emr_attr;
} efi_mem_range_t;

static efi_mem_range_t	*efi_mem_ranges;
static uint_t		efi_mem_nranges;

void
efi_memmap_init(void)
{
	uint64_t memmap_pa = 0;
	struct efi_map_header *mhdr;
	EFI_MEMORY_DESCRIPTOR *desc;
	size_t ndesc;
	size_t maplen;
	uint_t n = 0;

	if (do_bsys_getproplen(NULL, "efi-memmap") != sizeof (memmap_pa))
		return;
	(void) do_bsys_getprop(NULL, "efi-memmap", &memmap_pa);
	if (memmap_pa == 0 ||
	    !address_in_memlist(phys_install, memmap_pa, sizeof (*mhdr)))
		return;

	mhdr = (struct efi_map_header *)(hat_kpm_pfn2va(mmu_btop(memmap_pa)) +
	    (memmap_pa & MMU_PAGEOFFSET));
	if (mhdr->descriptor_size < sizeof (EFI_MEMORY_DESCRIPTOR) ||
	    mhdr->memory_size > SIZE_MAX - EFI_MAP_HEADER_SIZE)
		return;
	maplen = EFI_MAP_HEADER_SIZE + mhdr->memory_size;
	if (memmap_pa + maplen < memmap_pa ||
	    !address_in_memlist(phys_install, memmap_pa, maplen))
		return;
	ndesc = efi_mmap_ndesc(mhdr);
	if (ndesc == 0 || ndesc > UINT16_MAX)
		return;

	efi_mem_ranges = kmem_zalloc(ndesc * sizeof (efi_mem_range_t),
	    KM_SLEEP);
	desc = efi_mmap_start(mhdr);
	for (size_t i = 0; i < ndesc;
	    i++, desc = efi_mmap_next(desc, mhdr->descriptor_size)) {
		uint64_t start = desc->PhysicalStart;
		uint64_t npages = desc->NumberOfPages;

		if (npages == 0 ||
		    npages > (UINT64_MAX - start) >> EFI_PAGE_SHIFT)
			continue;

		efi_mem_ranges[n].emr_start = start;
		efi_mem_ranges[n].emr_end = start + (npages << EFI_PAGE_SHIFT);
		efi_mem_ranges[n].emr_type = desc->Type;
		efi_mem_ranges[n].emr_attr = desc->Attribute;
		n++;
	}
	efi_mem_nranges = n;
}

static const efi_mem_range_t *
efi_memmap_find(uint64_t pa)
{
	for (uint_t i = 0; i < efi_mem_nranges; i++) {
		if (pa >= efi_mem_ranges[i].emr_start &&
		    pa < efi_mem_ranges[i].emr_end)
			return (&efi_mem_ranges[i]);
	}

	return (NULL);
}

/*
 * The HAT cache attribute for [pa, pa + len): the most cacheable one that every
 * descriptor overlapping the range allows, or HAT_STRICTORDER if any part is
 * MMIO or not described.
 */
uint_t
efi_memmap_hat_attr(uint64_t pa, size_t len)
{
	uint64_t end = pa + len;
	uint64_t attr = UINT64_MAX;

	if (len == 0 || end < pa)
		return (HAT_STRICTORDER);

	for (uint64_t a = pa; a < end; ) {
		const efi_mem_range_t *r = efi_memmap_find(a);

		if (r == NULL)
			return (HAT_STRICTORDER);
		a = r->emr_end;
	}

	for (uint_t i = 0; i < efi_mem_nranges; i++) {
		const efi_mem_range_t *r = &efi_mem_ranges[i];

		if (r->emr_end <= pa || r->emr_start >= end)
			continue;
		if (r->emr_type == EfiMemoryMappedIO ||
		    r->emr_type == EfiMemoryMappedIOPortSpace)
			return (HAT_STRICTORDER);
		attr &= r->emr_attr;
	}

	if (attr & EFI_MEMORY_WB)
		return (HAT_STORECACHING_OK);
	if (attr & EFI_MEMORY_WT)
		return (HAT_LOADCACHING_OK);
	if (attr & EFI_MEMORY_WC)
		return (HAT_MERGING_OK);
	return (HAT_STRICTORDER);
}
