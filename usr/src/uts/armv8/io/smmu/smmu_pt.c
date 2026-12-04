/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2020-2021 Ruslan Bukin <br@bsdpad.com>
 * Copyright (c) 2014-2021 Andrew Turner
 * Copyright (c) 2014-2016 The FreeBSD Foundation
 * All rights reserved.
 *
 * This work was supported by Innovate UK project 105694, "Digital Security
 * by Design (DSbD) Technology Platform Prototype".
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

/*
 * Copyright 2026 Edgecast Cloud LLC.
 */

/*
 * Stage 1 translation tables for the SMMUv3: AArch64 format, 4KB granule,
 * 39 bit input addresses.
 *
 * Every table is a page of its own with a software shadow, and walks follow
 * the shadow.  A table is linked into its parent only after it has been
 * zeroed, an entry is written with one 64-bit store, and an entry that is in
 * use is never rewritten: it has to be unmapped, and the caller has to
 * invalidate it, before the address can be mapped again.  Tables are freed
 * only by smmu_pt_fini(), so an address that has had pages mapped cannot
 * take a block later, and spt_maxtables bounds what a domain can retain.
 * The caller's lock serialises everything here.
 *
 * Stage 1 has no write-only permission: a mapping made for writing can be
 * read as well.
 */

#include <sys/types.h>
#include <sys/atomic.h>
#include <sys/cmn_err.h>
#include <sys/ddi.h>
#include <sys/kmem.h>
#include <sys/smmu_impl.h>
#include <sys/sunddi.h>
#include <sys/sysmacros.h>

#define	SMMU_PT_L1SHIFT		30
#define	SMMU_PT_L2SHIFT		21
#define	SMMU_PT_L3SHIFT		12
#define	SMMU_PT_IDX(a, s)	(((a) >> (s)) & (SMMU_PT_NENT - 1))

static boolean_t
smmu_ptp_used(const smmu_ptp_t *ptp, uint_t idx)
{
	return ((ptp->spp_used[idx / 64] >> (idx % 64)) & 1);
}

static void
smmu_ptp_store(smmu_ptp_t *ptp, uint_t idx, uint64_t pte)
{
	volatile uint64_t *tbl = (volatile uint64_t *)ptp->spp_dma.sd_va;

	tbl[idx] = pte;
	smmu_sync_stores();

	if (pte != 0)
		ptp->spp_used[idx / 64] |= 1ULL << (idx % 64);
	else
		ptp->spp_used[idx / 64] &= ~(1ULL << (idx % 64));
}

/*
 * Make a table that is not part of the tree yet.  Every table gets the
 * array for its children, so that a spare can be used at any level.
 */
static smmu_ptp_t *
smmu_ptp_new(smmu_t *sc, boolean_t sleep)
{
	int kmflag = sleep ? KM_SLEEP : KM_NOSLEEP;
	smmu_ptp_t *ptp;

	if ((ptp = kmem_zalloc(sizeof (*ptp), kmflag)) == NULL)
		return (NULL);

	if ((ptp->spp_child = kmem_zalloc(
	    SMMU_PT_NENT * sizeof (smmu_ptp_t *), kmflag)) == NULL) {
		kmem_free(ptp, sizeof (*ptp));
		return (NULL);
	}

	if (smmu_dma_alloc_flags(sc, SMMU_PT_PAGESIZE, SMMU_PT_PAGESIZE,
	    &ptp->spp_dma, sleep) != 0) {
		kmem_free(ptp->spp_child,
		    SMMU_PT_NENT * sizeof (smmu_ptp_t *));
		kmem_free(ptp, sizeof (*ptp));
		return (NULL);
	}

	return (ptp);
}

static void
smmu_ptp_destroy(smmu_ptp_t *ptp)
{
	smmu_dma_free(&ptp->spp_dma);
	kmem_free(ptp->spp_child, SMMU_PT_NENT * sizeof (smmu_ptp_t *));
	kmem_free(ptp, sizeof (*ptp));
}

/*
 * Top up the spare tables.  The caller can block and does not hold the
 * lock; the tables are made outside it.
 */
void
smmu_pt_reserve(smmu_pt_t *pt)
{
	for (;;) {
		smmu_ptp_t *ptp;

		mutex_enter(pt->spt_lock);
		if (pt->spt_nspare >= SMMU_PT_NSPARE) {
			mutex_exit(pt->spt_lock);
			return;
		}
		mutex_exit(pt->spt_lock);

		if ((ptp = smmu_ptp_new(pt->spt_sc, B_TRUE)) == NULL)
			return;

		mutex_enter(pt->spt_lock);
		ptp->spp_next = pt->spt_spare;
		pt->spt_spare = ptp;
		pt->spt_nspare++;
		mutex_exit(pt->spt_lock);
	}
}

/*
 * A mapping made by a caller that cannot block takes its tables from the
 * spares first.
 */
static smmu_ptp_t *
smmu_ptp_alloc(smmu_pt_t *pt)
{
	smmu_ptp_t *ptp;

	if (pt->spt_ntables >= pt->spt_maxtables)
		return (NULL);

	if (pt->spt_nosleep && (ptp = pt->spt_spare) != NULL) {
		pt->spt_spare = ptp->spp_next;
		pt->spt_nspare--;
		ptp->spp_next = NULL;
	} else if ((ptp = smmu_ptp_new(pt->spt_sc, !pt->spt_nosleep)) ==
	    NULL) {
		return (NULL);
	}

	pt->spt_ntables++;
	return (ptp);
}

static void
smmu_ptp_free(smmu_pt_t *pt, smmu_ptp_t *ptp)
{
	for (uint_t i = 0; i < SMMU_PT_NENT; i++) {
		if (ptp->spp_child[i] != NULL)
			smmu_ptp_free(pt, ptp->spp_child[i]);
	}

	smmu_ptp_destroy(ptp);
	pt->spt_ntables--;
}

/*
 * The table below entry idx of a level 1 or level 2 table, made if alloc is
 * set and there is none.  NULL with *errp EEXIST means a block is mapped
 * there.
 */
static smmu_ptp_t *
smmu_ptp_child(smmu_pt_t *pt, smmu_ptp_t *ptp, uint_t idx, boolean_t leaf,
    boolean_t alloc, int *errp)
{
	smmu_ptp_t *child = ptp->spp_child[idx];

	if (child != NULL)
		return (child);

	if (smmu_ptp_used(ptp, idx)) {
		*errp = EEXIST;
		return (NULL);
	}

	*errp = ENOENT;
	if (!alloc)
		return (NULL);

	if ((child = smmu_ptp_alloc(pt)) == NULL) {
		*errp = ENOMEM;
		return (NULL);
	}

	/* The zeroed table reaches memory before anything points at it. */
	smmu_sync_stores();
	ptp->spp_child[idx] = child;
	smmu_ptp_store(ptp, idx,
	    (child->spp_dma.sd_pa & SMMU_PTE_ADDR) | SMMU_PTE_TABLE);
	return (child);
}

/*
 * Find the table and index of the entry that maps iova: a level 2 entry if
 * block is set, a level 3 entry otherwise.
 */
static int
smmu_pt_entry(smmu_pt_t *pt, uint64_t iova, boolean_t block, boolean_t alloc,
    smmu_ptp_t **ptpp, uint_t *idxp)
{
	smmu_ptp_t *l2, *l3;
	int err = 0;

	l2 = smmu_ptp_child(pt, pt->spt_root,
	    SMMU_PT_IDX(iova, SMMU_PT_L1SHIFT), B_FALSE, alloc, &err);
	if (l2 == NULL)
		return (err);

	if (block) {
		*ptpp = l2;
		*idxp = SMMU_PT_IDX(iova, SMMU_PT_L2SHIFT);
		return (0);
	}

	l3 = smmu_ptp_child(pt, l2, SMMU_PT_IDX(iova, SMMU_PT_L2SHIFT),
	    B_TRUE, alloc, &err);
	if (l3 == NULL)
		return (err);

	*ptpp = l3;
	*idxp = SMMU_PT_IDX(iova, SMMU_PT_L3SHIFT);
	return (0);
}

static boolean_t
smmu_pt_range_ok(uint64_t iova, uint64_t len)
{
	return (len != 0 && ((iova | len) & SMMU_PT_PAGEMASK) == 0 &&
	    iova < (1ULL << SMMU_PT_IAS) &&
	    len <= (1ULL << SMMU_PT_IAS) - iova);
}

/*
 * Whether the mapping at iova, with len left to map, is to be a block.
 */
static boolean_t
smmu_pt_is_block(uint64_t iova, uint64_t pa, uint64_t len, smmu_prot_t prot)
{
	return ((prot & SMMU_PROT_BLOCK) && len >= SMMU_PT_BLOCKSIZE &&
	    ((iova | pa) & (SMMU_PT_BLOCKSIZE - 1)) == 0);
}

/*
 * Map len bytes at iova to pa.  Nothing is mapped unless all of it can be:
 * EEXIST if any of the range is mapped already.
 */
int
smmu_pt_map(smmu_pt_t *pt, uint64_t iova, uint64_t pa, uint64_t len,
    smmu_prot_t prot)
{
	uint64_t attr = SMMU_PTE_AF | SMMU_PTE_NG | SMMU_PTE_SH_IS |
	    SMMU_PTE_AP_UNPRIV | SMMU_PTE_PXN | SMMU_PTE_UXN;
	smmu_ptp_t *ptp;
	uint_t idx;
	int err;

	ASSERT(MUTEX_HELD(pt->spt_lock));

	if (!smmu_pt_range_ok(iova, len) || (pa & SMMU_PT_PAGEMASK) != 0 ||
	    pa >= (1ULL << pt->spt_sc->smmu_pa_bits) ||
	    len > (1ULL << pt->spt_sc->smmu_pa_bits) - pa ||
	    (prot & (SMMU_PROT_READ | SMMU_PROT_WRITE)) == 0) {
		return (EINVAL);
	}

	pt->spt_nosleep = (prot & SMMU_PROT_NOSLEEP) != 0;

	if (!(prot & SMMU_PROT_WRITE))
		attr |= SMMU_PTE_AP_RDONLY;
	attr |= SMMU_PTE_ATTRINDX((prot & SMMU_PROT_DEVICE) ?
	    SMMU_MAIR_DEVICE : SMMU_MAIR_NORMAL);

	for (uint64_t off = 0, size; off < len; off += size) {
		boolean_t block = smmu_pt_is_block(iova + off, pa + off,
		    len - off, prot);

		size = block ? SMMU_PT_BLOCKSIZE : SMMU_PT_PAGESIZE;
		if ((err = smmu_pt_entry(pt, iova + off, block, B_TRUE, &ptp,
		    &idx)) != 0) {
			return (err);
		}
		if (smmu_ptp_used(ptp, idx))
			return (EEXIST);
	}

	for (uint64_t off = 0, size; off < len; off += size) {
		boolean_t block = smmu_pt_is_block(iova + off, pa + off,
		    len - off, prot);

		size = block ? SMMU_PT_BLOCKSIZE : SMMU_PT_PAGESIZE;
		VERIFY0(smmu_pt_entry(pt, iova + off, block, B_FALSE, &ptp,
		    &idx));
		smmu_ptp_store(ptp, idx, ((pa + off) & SMMU_PTE_ADDR) | attr |
		    (block ? SMMU_PTE_BLOCK : SMMU_PTE_PAGE));
	}

	return (0);
}

/*
 * Find what maps iova: its table, index and size.
 */
static int
smmu_pt_mapping(smmu_pt_t *pt, uint64_t iova, smmu_ptp_t **ptpp, uint_t *idxp,
    uint64_t *sizep)
{
	int err;

	*sizep = SMMU_PT_PAGESIZE;
	err = smmu_pt_entry(pt, iova, B_FALSE, B_FALSE, ptpp, idxp);
	if (err == EEXIST) {
		*sizep = SMMU_PT_BLOCKSIZE;
		err = smmu_pt_entry(pt, iova, B_TRUE, B_FALSE, ptpp, idxp);
	}
	if (err == 0 && !smmu_ptp_used(*ptpp, *idxp))
		err = ENOENT;

	return (err);
}

/*
 * Unmap len bytes at iova.  Nothing is unmapped unless all of the range is
 * mapped and no block lies partly outside it.
 */
int
smmu_pt_unmap(smmu_pt_t *pt, uint64_t iova, uint64_t len)
{
	smmu_ptp_t *ptp;
	uint64_t size;
	uint_t idx;
	int err;

	ASSERT(MUTEX_HELD(pt->spt_lock));

	if (!smmu_pt_range_ok(iova, len))
		return (EINVAL);

	for (uint64_t off = 0; off < len; off += size) {
		if ((err = smmu_pt_mapping(pt, iova + off, &ptp, &idx,
		    &size)) != 0) {
			return (err);
		}
		if (((iova + off) & (size - 1)) != 0 || size > len - off)
			return (EINVAL);
	}

	for (uint64_t off = 0; off < len; off += size) {
		VERIFY0(smmu_pt_mapping(pt, iova + off, &ptp, &idx, &size));
		smmu_ptp_store(ptp, idx, 0);
	}

	return (0);
}

boolean_t
smmu_pt_lookup(smmu_pt_t *pt, uint64_t iova, uint64_t *pap, smmu_prot_t *protp)
{
	smmu_ptp_t *ptp;
	uint64_t size, pte;
	uint_t idx;

	ASSERT(MUTEX_HELD(pt->spt_lock));

	if (iova >= (1ULL << SMMU_PT_IAS) ||
	    smmu_pt_mapping(pt, iova & ~SMMU_PT_PAGEMASK, &ptp, &idx,
	    &size) != 0) {
		return (B_FALSE);
	}

	pte = ((uint64_t *)ptp->spp_dma.sd_va)[idx];
	*pap = (pte & SMMU_PTE_ADDR & ~(size - 1)) | (iova & (size - 1));
	*protp = SMMU_PROT_READ |
	    ((pte & SMMU_PTE_AP_RDONLY) ? 0 : SMMU_PROT_WRITE);
	return (B_TRUE);
}

int
smmu_pt_init(smmu_t *sc, smmu_pt_t *pt, kmutex_t *lock)
{
	bzero(pt, sizeof (*pt));
	pt->spt_sc = sc;
	pt->spt_lock = lock;
	pt->spt_maxtables = SMMU_DOM_MAXTABLES;

	if ((pt->spt_root = smmu_ptp_alloc(pt)) == NULL)
		return (ENOMEM);

	return (0);
}

void
smmu_pt_fini(smmu_pt_t *pt)
{
	smmu_ptp_t *ptp;

	while ((ptp = pt->spt_spare) != NULL) {
		pt->spt_spare = ptp->spp_next;
		smmu_ptp_destroy(ptp);
	}
	pt->spt_nspare = 0;

	if (pt->spt_root != NULL) {
		smmu_ptp_free(pt, pt->spt_root);
		pt->spt_root = NULL;
	}
}
