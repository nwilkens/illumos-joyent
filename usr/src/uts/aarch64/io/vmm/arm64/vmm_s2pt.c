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
 * Stage-2 translation table entries for the generic page table code in
 * vmm_gpt.c.  The table uses the 4K granule and starts at level 1, which
 * vmm_gpt.c calls LEVEL3.
 *
 * Mappings depend on FEAT_S2FWB with HCR_EL2.FWB set: stage 2 then forces
 * guest RAM to Normal Write-Back, whatever attributes the guest chooses at
 * stage 1, so the guest can never observe DRAM behind a dirty host cache line.
 * The module refuses to load without FWB.
 *
 * Executable mappings start out execute-never, with a software bit recording
 * that execution is allowed.  The first instruction fetch faults, and
 * vmm_s2pt_enable_exec() makes the instruction cache coherent with whatever
 * the host or the guest wrote to the page before clearing XN.  Code that
 * userspace loads after the page was mapped is then seen by the guest.
 */

#include <sys/types.h>
#include <sys/stdbool.h>
#include <sys/atomic.h>
#include <sys/mman.h>
#include <sys/systm.h>
#include <sys/vmsystm.h>
#include <sys/archsystm.h>
#include <vm/hat_aarch64.h>

#include <sys/vmm_gpt.h>
#include <sys/vmm_gpt_impl.h>
#include <sys/vmm_kernel.h>

#define	S2_DESC_VALID		(1UL << 0)
#define	S2_DESC_TYPE		(1UL << 1)	/* table or page */
#define	S2_ATTR_S2AP_R		(1UL << 6)
#define	S2_ATTR_S2AP_W		(1UL << 7)
#define	S2_ATTR_SH_INNER	(3UL << 8)
#define	S2_ATTR_AF		(1UL << 10)
#define	S2_ATTR_XN		(1UL << 54)
#define	S2_SW_EXEC		(1UL << 55)	/* ignored by hardware */
#define	S2_ADDR_MASK		0x0000fffffffff000UL

/* MemAttr[3:0] with HCR_EL2.FWB set */
#define	S2_MEMATTR_SHIFT	2
#define	S2_MEMATTR_FWB_DEV	(0x1UL << S2_MEMATTR_SHIFT)	/* nGnRE */
#define	S2_MEMATTR_FWB_WB	(0x6UL << S2_MEMATTR_SHIFT)

uint64_t
vmm_gpti_map_table(pfn_t pfn)
{
	return (((uint64_t)pfn << PAGESHIFT) | S2_DESC_TYPE | S2_DESC_VALID);
}

uint64_t
vmm_gpti_map_page(pfn_t pfn, uint_t prot, uint8_t attr)
{
	uint64_t pte;

	pte = ((uint64_t)pfn << PAGESHIFT) | S2_ATTR_AF | S2_ATTR_SH_INNER |
	    S2_DESC_TYPE | S2_DESC_VALID;
	pte |= (attr == MTRR_TYPE_WB) ? S2_MEMATTR_FWB_WB : S2_MEMATTR_FWB_DEV;
	if ((prot & PROT_READ) != 0)
		pte |= S2_ATTR_S2AP_R;
	if ((prot & PROT_WRITE) != 0)
		pte |= S2_ATTR_S2AP_W;
	pte |= S2_ATTR_XN;
	if ((prot & PROT_EXEC) != 0)
		pte |= S2_SW_EXEC;

	/*
	 * A guest DC IVAC on this page must not expose stale DRAM behind lines
	 * the host dirtied (zeroing, loading), so push them to the PoC first.
	 */
	if (pf_is_memory(pfn) != 0)
		sync_data_memory(hat_kpm_pfn2va(pfn), PAGESIZE);

	return (pte);
}

bool
vmm_gpti_parse(uint64_t pte, pfn_t *pfnp, uint_t *protp)
{
	if ((pte & S2_DESC_VALID) == 0)
		return (false);

	if (pfnp != NULL)
		*pfnp = (pfn_t)((pte & S2_ADDR_MASK) >> PAGESHIFT);
	if (protp != NULL) {
		uint_t prot = 0;

		if ((pte & S2_ATTR_S2AP_R) != 0)
			prot |= PROT_READ;
		if ((pte & S2_ATTR_S2AP_W) != 0)
			prot |= PROT_WRITE;
		if ((pte & (S2_ATTR_XN | S2_SW_EXEC)) != S2_ATTR_XN)
			prot |= PROT_EXEC;
		*protp = prot;
	}
	return (true);
}

/*
 * Clear XN on the stage-2 entry at ptep, which maps pfn, if its mapping allows
 * execution.  Returns false if it does not.  The caller holds the vmspace
 * mapping in place and invalidates any TLB entry that still has XN.
 */
bool
vmm_s2pt_enable_exec(uint64_t *ptep, pfn_t pfn)
{
	for (;;) {
		const uint64_t old = *(volatile uint64_t *)ptep;

		if ((old & S2_DESC_VALID) == 0 ||
		    ((old & S2_ADDR_MASK) >> PAGESHIFT) != pfn)
			return (false);
		if ((old & S2_SW_EXEC) == 0)
			return ((old & S2_ATTR_XN) == 0);

		if (pf_is_memory(pfn) != 0)
			sync_icache(hat_kpm_pfn2va(pfn), PAGESIZE);
		if (atomic_cas_64(ptep, old,
		    old & ~(S2_ATTR_XN | S2_SW_EXEC)) == old)
			return (true);
	}
}

static uint64_t
s2_get_pmtp(pfn_t root_pfn, bool track_dirty __unused)
{
	return ((uint64_t)root_pfn << PAGESHIFT);
}

static bool
s2_hw_ad_supported(void)
{
	return (false);
}

struct vmm_pte_impl s2_pte_impl = {
	.vpi_map_table		= vmm_gpti_map_table,
	.vpi_map_page		= vmm_gpti_map_page,
	.vpi_pte_parse		= vmm_gpti_parse,
	.vpi_bit_accessed	= 0,
	.vpi_bit_dirty		= 0,
	.vpi_get_pmtp		= s2_get_pmtp,
	.vpi_hw_ad_supported	= s2_hw_ad_supported,
};
